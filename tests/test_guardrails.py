import os
import time

import psycopg2
import pytest
import redis

PROXY_HOST = os.getenv("PROXY_HOST", "localhost")
PROXY_PORT = int(os.getenv("PROXY_PORT", "5433"))
POSTGRES_DB = os.getenv("POSTGRES_DB", "queryshield")
POSTGRES_USER = os.getenv("POSTGRES_USER", "queryshield")
POSTGRES_PASSWORD = os.getenv("POSTGRES_PASSWORD", "queryshield")


def connect():
    return psycopg2.connect(
        host=PROXY_HOST,
        port=PROXY_PORT,
        dbname=POSTGRES_DB,
        user=POSTGRES_USER,
        password=POSTGRES_PASSWORD,
        connect_timeout=5,
    )


def test_normal_query_passthrough():
    with connect() as connection:
        with connection.cursor() as cursor:
            cursor.execute(
                "SELECT id, user_id, status, category, amount, created_at "
                "FROM orders WHERE id = %s",
                (42,),
            )
            row = cursor.fetchone()
    assert row is not None
    assert row[0] == 42


def test_pii_column_is_blocked():
    with connect() as connection:
        with connection.cursor() as cursor:
            with pytest.raises(psycopg2.Error) as error:
                cursor.execute("SELECT ssn FROM users LIMIT 1")
    assert error.value.pgcode == "42501"
    assert "Blocked PII column access" in str(error.value)


def test_aggregated_pii_is_allowed():
    with connect() as connection:
        with connection.cursor() as cursor:
            cursor.execute("SELECT count(ssn) FROM users")
            count = cursor.fetchone()[0]
    assert count == 10000


def test_unbounded_full_table_scan_is_blocked():
    with connect() as connection:
        with connection.cursor() as cursor:
            with pytest.raises(psycopg2.Error) as error:
                cursor.execute("SELECT * FROM orders")
    assert error.value.pgcode == "54000"
    assert "Blocked unbounded full-table scan" in str(error.value)


def test_bounded_select_star_is_allowed():
    with connect() as connection:
        with connection.cursor() as cursor:
            cursor.execute("SELECT * FROM orders LIMIT 1")
            row = cursor.fetchone()
    assert row is not None


def test_unbounded_users_wildcard_is_a_full_scan_violation():
    with connect() as connection:
        with connection.cursor() as cursor:
            with pytest.raises(psycopg2.Error) as error:
                cursor.execute("SELECT * FROM users")
    assert error.value.pgcode == "54000"
    assert "Blocked unbounded full-table scan" in str(error.value)


def test_wildcard_with_extra_columns_cannot_leak_pii():
    with connect() as connection:
        with connection.cursor() as cursor:
            with pytest.raises(psycopg2.Error) as error:
                cursor.execute("SELECT *, id FROM users LIMIT 1")
    assert error.value.pgcode == "42501"


def test_unscoped_delete_is_blocked():
    with connect() as connection:
        with connection.cursor() as cursor:
            with pytest.raises(psycopg2.Error) as error:
                cursor.execute("DELETE FROM orders")
    assert error.value.pgcode == "42501"
    assert "unscoped DELETE/UPDATE" in str(error.value)


def test_atomic_rate_limiter_returns_sqlstate_53300():
    redis_client = redis.Redis(
        host=os.getenv("REDIS_HOST", "localhost"),
        port=int(os.getenv("REDIS_PORT", "6379")),
        db=int(os.getenv("REDIS_DB", "0")),
        password=os.getenv("REDIS_PASSWORD") or None,
        decode_responses=True,
    )
    keys = []
    try:
        # Isolate this test from token buckets created by earlier tests.
        existing_keys = redis_client.keys("qs:rate:*")
        if existing_keys:
            redis_client.delete(*existing_keys)

        connection = connect()
        try:
            with connection.cursor() as cursor:
                cursor.execute("SELECT 1")
                cursor.fetchone()
                keys = redis_client.keys("qs:rate:*")
                assert keys, "The proxy should create a per-client token bucket"
                now_ms = int(time.time() * 1000)
                for key in keys:
                    redis_client.hset(key, mapping={"tokens": 0, "timestamp": now_ms})

                with pytest.raises(psycopg2.Error) as error:
                    cursor.execute("SELECT 1")
                assert error.value.pgcode == "53300"
                assert "Rate Limit" in str(error.value)
        finally:
            connection.close()
    finally:
        if keys:
            redis_client.delete(*keys)
        redis_client.close()