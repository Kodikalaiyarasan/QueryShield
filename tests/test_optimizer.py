import hashlib
import json
import os
import re
import sys
import time
from pathlib import Path

import psycopg2
import pytest
import redis

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "optimizer"))

from app.bedrock_client import BedrockOptimizer, rule_based_analysis  # noqa: E402
from app.config import Settings  # noqa: E402
from app.explainer import parse_explain_plan  # noqa: E402
from app.models import Recommendation  # noqa: E402
from app.store import RecommendationStore  # noqa: E402

PROXY_HOST = os.getenv("PROXY_HOST", "localhost")
PROXY_PORT = int(os.getenv("PROXY_PORT", "5433"))
POSTGRES_DB = os.getenv("POSTGRES_DB", "queryshield")
POSTGRES_USER = os.getenv("POSTGRES_USER", "queryshield")
POSTGRES_PASSWORD = os.getenv("POSTGRES_PASSWORD", "queryshield")
REDIS_HOST = os.getenv("REDIS_HOST", "localhost")
REDIS_PORT = int(os.getenv("REDIS_PORT", "6379"))


def normalize_sql(sql: str) -> str:
    normalized = " ".join(sql.strip().lower().split())
    normalized = re.sub(r"'(?:''|\\.|[^'])*'", "?", normalized)
    normalized = re.sub(r"(?<![\w$])\d+(?:\.\d+)?(?![\w$])", "?", normalized)
    return normalized


def test_sql_fingerprint_normalization_through_proxy():
    first = "SELECT id, status FROM orders WHERE id = 123 AND status = 'shipped'"
    second = "  select  id, status from orders where id = 456 and status = 'delivered'  "
    expected_normalized = "select id, status from orders where id = ? and status = ?"
    assert normalize_sql(first) == expected_normalized
    assert normalize_sql(second) == expected_normalized

    fingerprint = hashlib.sha256(expected_normalized.encode()).hexdigest()
    connection = psycopg2.connect(
        host=PROXY_HOST,
        port=PROXY_PORT,
        dbname=POSTGRES_DB,
        user=POSTGRES_USER,
        password=POSTGRES_PASSWORD,
        connect_timeout=5,
    )
    try:
        with connection.cursor() as cursor:
            cursor.execute(first)
            cursor.fetchall()
            cursor.execute(second)
            cursor.fetchall()
    finally:
        connection.close()

    redis_client = redis.Redis(host=REDIS_HOST, port=REDIS_PORT, decode_responses=True)
    try:
        cached = redis_client.get(f"qs:decision:{fingerprint}")
    finally:
        redis_client.close()
    assert cached == "ALLOW"


def test_explain_json_parsing_extracts_seq_scan_sort_filter_and_cost():
    plan = [
        {
            "Plan": {
                "Node Type": "Limit",
                "Startup Cost": 100.0,
                "Total Cost": 1234.5,
                "Plan Rows": 20,
                "Plan Width": 64,
                "Plans": [
                    {
                        "Node Type": "Sort",
                        "Sort Key": ["created_at DESC"],
                        "Plans": [
                            {
                                "Node Type": "Seq Scan",
                                "Relation Name": "orders",
                                "Filter": "((status = 'shipped') AND (category = 'electronics'))",
                                "Plan Rows": 2000,
                                "Shared Hit Blocks": 1200,
                            }
                        ],
                    }
                ],
            }
        }
    ]
    summary, nodes = parse_explain_plan(plan)
    assert summary["root_node_type"] == "Limit"
    assert summary["total_cost"] == 1234.5
    assert summary["plan_rows"] == 20
    assert summary["seq_scan_count"] == 1
    assert summary["seq_scan_tables"] == ["orders"]
    assert summary["sort_count"] == 1
    assert summary["sort_keys"] == ["created_at DESC"]
    assert summary["shared_hit_blocks"] == 1200
    assert len(nodes) == 3


def test_rule_based_analysis_generates_real_composite_index():
    sql = (
        "SELECT id, user_id, status, category, amount, created_at FROM orders "
        "WHERE status = 'shipped' AND category = 'electronics' "
        "ORDER BY created_at DESC LIMIT 20"
    )
    summary = {
        "seq_scan_count": 1,
        "seq_scan_tables": ["orders"],
        "sort_count": 1,
        "total_cost": 5000.0,
        "plan_rows": 2000,
    }
    advice = rule_based_analysis(sql, summary, [])
    assert advice.estimated_impact == "HIGH"
    assert advice.recommended_indexes == [
        "CREATE INDEX CONCURRENTLY IF NOT EXISTS "
        "idx_orders_status_category_created_at "
        "ON public.orders (status, category, created_at DESC)"
    ]


class FakeBedrockRuntime:
    def __init__(self):
        self.calls = []

    def invoke_model(self, **kwargs):
        self.calls.append(kwargs)
        body = {
            "content": [
                {
                    "type": "text",
                    "text": json.dumps(
                        {
                            "root_cause": "Sequential scan",
                            "recommended_indexes": [
                                "CREATE INDEX CONCURRENTLY IF NOT EXISTS "
                                "idx_orders_status_category_created_at "
                                "ON public.orders (status, category, created_at DESC)"
                            ],
                            "rewritten_sql": "SELECT * FROM orders WHERE status = 'shipped'",
                            "reasoning": "Composite index matches filter and sort order.",
                            "estimated_impact": "HIGH",
                        }
                    ),
                }
            ]
        }
        return {"body": type("Body", (), {"read": lambda self: json.dumps(body).encode()})()}


def test_bedrock_client_strict_json_response_path():
    settings = Settings(mock_bedrock=False, bedrock_model_id="test-model")
    client = FakeBedrockRuntime()
    optimizer = BedrockOptimizer(settings, client=client)
    advice = optimizer.analyze("SELECT * FROM orders", {"seq_scan_count": 1}, [])
    assert advice.estimated_impact == "HIGH"
    assert "CREATE INDEX CONCURRENTLY" in advice.recommended_indexes[0]
    assert client.calls[0]["modelId"] == "test-model"


def test_index_validation_rejects_unsafe_llm_sql():
    valid, _ = RecommendationStore.validate_index_statement(
        "CREATE INDEX CONCURRENTLY IF NOT EXISTS idx_orders_status_created_at "
        "ON public.orders (status, created_at DESC)"
    )
    assert valid

    invalid, reason = RecommendationStore.validate_index_statement(
        "CREATE INDEX CONCURRENTLY IF NOT EXISTS idx_x ON public.orders (status); "
        "DROP TABLE users"
    )
    assert not invalid
    assert "single index" in reason or "one index" in reason


@pytest.mark.asyncio
async def test_redis_recommendation_dedup_and_lock():
    settings = Settings(
        redis_host=REDIS_HOST,
        redis_port=REDIS_PORT,
        redis_db=int(os.getenv("REDIS_DB", "0")),
        redis_password=os.getenv("REDIS_PASSWORD") or None,
    )
    store = RecommendationStore(settings)
    await store.connect()
    fingerprint = hashlib.sha256(f"dedup-{time.time_ns()}".encode()).hexdigest()
    try:
        recommendation = Recommendation(
            fingerprint=fingerprint,
            sql="SELECT id FROM orders WHERE status = 'shipped'",
            latency_ms=30.0,
            root_cause="Sequential scan",
            recommended_indexes=[],
            rewritten_sql="SELECT id FROM orders WHERE status = 'shipped'",
            reasoning="Test recommendation",
            estimated_impact="LOW",
        )
        await store.save_recommendation(recommendation)
        assert await store.recommendation_exists(fingerprint)
        loaded = await store.get_recommendation(fingerprint)
        assert loaded is not None
        assert loaded.fingerprint == fingerprint

        assert await store.acquire_optimization_lock(fingerprint)
        assert not await store.acquire_optimization_lock(fingerprint)
        await store.release_optimization_lock(fingerprint)
        assert await store.acquire_optimization_lock(fingerprint)
    finally:
        await store.release_optimization_lock(fingerprint)
        await store.redis.delete(f"qs:opt:{fingerprint}")
        await store.close()