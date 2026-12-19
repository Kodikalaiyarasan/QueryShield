#!/usr/bin/env python3
"""Measure real end-to-end latency before and after applying a recommendation."""

import hashlib
import json
import os
import re
import statistics
import sys
import time
import urllib.error
import urllib.request

import psycopg2

PROXY_HOST = os.getenv("PROXY_HOST", "localhost")
PROXY_PORT = int(os.getenv("PROXY_PORT", "5433"))
OPTIMIZER_URL = os.getenv("OPTIMIZER_URL", "http://localhost:8000").rstrip("/")
POSTGRES_DB = os.getenv("POSTGRES_DB", "queryshield")
POSTGRES_USER = os.getenv("POSTGRES_USER", "queryshield")
POSTGRES_PASSWORD = os.getenv("POSTGRES_PASSWORD", "queryshield")
ITERATIONS = int(os.getenv("BENCHMARK_ITERATIONS", "200"))
WAIT_SECONDS = int(os.getenv("BENCHMARK_WAIT_SECONDS", "120"))

QUERY = (
    "SELECT id, user_id, status, category, amount, created_at FROM orders "
    "WHERE status = 'shipped' AND category = 'electronics' "
    "ORDER BY created_at DESC LIMIT 20"
)


def normalize_sql(sql: str) -> str:
    normalized = " ".join(sql.strip().lower().split())
    normalized = re.sub(r"'(?:''|\\.|[^'])*'", "?", normalized)
    normalized = re.sub(r"(?<![\w$])\d+(?:\.\d+)?(?![\w$])", "?", normalized)
    return normalized


def connect():
    return psycopg2.connect(
        host=PROXY_HOST,
        port=PROXY_PORT,
        dbname=POSTGRES_DB,
        user=POSTGRES_USER,
        password=POSTGRES_PASSWORD,
        connect_timeout=5,
    )


def run_queries(connection) -> list[float]:
    latencies = []
    with connection.cursor() as cursor:
        for _ in range(ITERATIONS):
            started = time.perf_counter()
            cursor.execute(QUERY)
            cursor.fetchall()
            latencies.append((time.perf_counter() - started) * 1000.0)
    return latencies


def percentile(values: list[float], percent: float) -> float:
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    position = (len(ordered) - 1) * percent
    lower = int(position)
    upper = min(lower + 1, len(ordered) - 1)
    fraction = position - lower
    return ordered[lower] * (1.0 - fraction) + ordered[upper] * fraction


def api_request(path: str, method: str = "GET", headers: dict | None = None) -> dict:
    request = urllib.request.Request(
        OPTIMIZER_URL + path,
        method=method,
        headers=headers or {},
    )
    try:
        with urllib.request.urlopen(request, timeout=90) as response:
            return json.loads(response.read().decode())
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode(errors="replace")
        if exc.code == 404:
            return {}
        raise RuntimeError(f"Optimizer API {method} {path} failed: {exc.code} {detail}") from exc


def wait_for_recommendation(fingerprint: str) -> dict:
    deadline = time.time() + WAIT_SECONDS
    while time.time() < deadline:
        recommendation = api_request(f"/api/v1/recommendations/{fingerprint}")
        if recommendation:
            return recommendation
        time.sleep(1)
    raise TimeoutError(
        f"No recommendation appeared for {fingerprint} within {WAIT_SECONDS}s. "
        "Check that baseline latency exceeds SLOW_QUERY_THRESHOLD_MS and the worker is healthy."
    )


def summarize(latencies: list[float]) -> dict:
    return {
        "p50": percentile(latencies, 0.50),
        "p95": percentile(latencies, 0.95),
        "p99": percentile(latencies, 0.99),
        "mean": statistics.fmean(latencies),
        "min": min(latencies),
        "max": max(latencies),
    }


def print_summary(label: str, summary: dict) -> None:
    print(
        f"{label}: p50={summary['p50']:.3f} ms  p95={summary['p95']:.3f} ms  "
        f"p99={summary['p99']:.3f} ms  mean={summary['mean']:.3f} ms"
    )


def main() -> int:
    normalized = normalize_sql(QUERY)
    fingerprint = hashlib.sha256(normalized.encode()).hexdigest()
    print(f"Query fingerprint: {fingerprint}")
    print(f"Normalized SQL: {normalized}")
    print(f"Running {ITERATIONS} baseline queries through {PROXY_HOST}:{PROXY_PORT} ...")

    connection = connect()
    try:
        baseline = summarize(run_queries(connection))
    finally:
        connection.close()
    print_summary("Baseline", baseline)

    print("Waiting for asynchronous optimizer recommendation ...")
    recommendation = wait_for_recommendation(fingerprint)
    print(f"Root cause: {recommendation.get('root_cause')}")
    print(f"Analysis source: {recommendation.get('analysis_source')}")
    print(f"Plan: {json.dumps(recommendation.get('plan_summary', {}), sort_keys=True)}")
    indexes = recommendation.get("recommended_indexes", [])
    if not indexes:
        print("Recommendation contains no index; cannot run the after-benchmark.", file=sys.stderr)
        return 2
    for statement in indexes:
        print(f"Recommended: {statement}")

    applied = api_request(
        f"/api/v1/recommendations/{fingerprint}/apply",
        method="POST",
        headers={"X-Confirm-Apply": "true"},
    )
    print(f"Applied indexes: {json.dumps(applied.get('applied_indexes', []))}")

    connection = connect()
    try:
        after = summarize(run_queries(connection))
    finally:
        connection.close()
    print_summary("After   ", after)

    print("Latency reduction (exact for this run):")
    for metric in ("p50", "p95", "p99", "mean"):
        reduction = ((baseline[metric] - after[metric]) / baseline[metric]) * 100.0
        print(f"  {metric.upper()}: {reduction:.2f}%")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())