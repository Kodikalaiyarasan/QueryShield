import json
import logging
import re
from typing import Any

import redis.asyncio as redis
from redis.exceptions import ResponseError

from app.config import Settings
from app.models import Recommendation, SlowQuery, Stats

logger = logging.getLogger(__name__)

_STAT_FIELDS = {
    "total_queries": "total_queries",
    "blocked_pii": "blocked_pii",
    "blocked_full_scans": "blocked_full_scans",
    "slow_queries_queued": "slow_queries_queued",
    "cache_hits": "cache_hits",
    "deduped_llm_calls": "deduped_llm_calls",
    "rate_limited": "rate_limited",
}


class RecommendationStore:
    def __init__(self, settings: Settings):
        self.settings = settings
        self.redis: redis.Redis = redis.Redis(
            host=settings.redis_host,
            port=settings.redis_port,
            db=settings.redis_db,
            password=settings.redis_password or None,
            decode_responses=True,
            socket_connect_timeout=2,
            socket_timeout=settings.worker_poll_timeout_seconds + 5,
            health_check_interval=30,
        )

    async def connect(self) -> None:
        await self.redis.ping()

    async def close(self) -> None:
        await self.redis.aclose()

    async def next_slow_query(self) -> SlowQuery | None:
        item = await self.redis.brpop(
            self.settings.slow_queue, timeout=self.settings.worker_poll_timeout_seconds
        )
        if item is None:
            return None
        _, payload = item
        try:
            return SlowQuery.model_validate_json(payload)
        except (ValueError, TypeError):
            logger.exception("Discarding malformed slow-query payload: %s", payload[:500])
            return None

    async def recommendation_exists(self, fingerprint: str) -> bool:
        return bool(await self.redis.exists(f"qs:opt:{fingerprint}"))

    async def acquire_optimization_lock(self, fingerprint: str) -> bool:
        return bool(
            await self.redis.set(
                f"qs:opt:lock:{fingerprint}",
                "1",
                ex=self.settings.optimization_lock_ttl_seconds,
                nx=True,
            )
        )

    async def release_optimization_lock(self, fingerprint: str) -> None:
        await self.redis.delete(f"qs:opt:lock:{fingerprint}")

    async def save_recommendation(self, recommendation: Recommendation) -> None:
        await self.redis.set(
            f"qs:opt:{recommendation.fingerprint}",
            recommendation.model_dump_json(),
        )

    async def get_recommendation(self, fingerprint: str) -> Recommendation | None:
        payload = await self.redis.get(f"qs:opt:{fingerprint}")
        if payload is None:
            return None
        try:
            return Recommendation.model_validate_json(payload)
        except ValueError:
            logger.exception("Invalid recommendation stored for %s", fingerprint)
            return None

    async def list_recommendations(self, limit: int = 100, offset: int = 0) -> list[Recommendation]:
        recommendations: list[Recommendation] = []
        async for key in self.redis.scan_iter(match="qs:opt:*", count=200):
            if key.startswith("qs:opt:lock:"):
                continue
            payload = await self.redis.get(key)
            if payload is None:
                continue
            try:
                recommendations.append(Recommendation.model_validate_json(payload))
            except ValueError:
                logger.warning("Skipping malformed recommendation at %s", key)
        recommendations.sort(key=lambda item: item.created_at, reverse=True)
        return recommendations[offset : offset + limit]

    async def mark_deduped_llm_call(self) -> None:
        await self.redis.incr("qs:stats:deduped_llm_calls")

    async def get_stats(self) -> Stats:
        keys = [f"qs:stats:{name}" for name in _STAT_FIELDS.values()]
        values = await self.redis.mget(keys)
        stats_values: dict[str, Any] = {}
        for name, value in zip(_STAT_FIELDS, values):
            try:
                stats_values[name] = int(value or 0)
            except (TypeError, ValueError):
                stats_values[name] = 0

        queue_depth = await self.redis.llen(self.settings.slow_queue)
        recommendation_count = 0
        async for key in self.redis.scan_iter(match="qs:opt:*", count=200):
            if not key.startswith("qs:opt:lock:"):
                recommendation_count += 1

        return Stats(
            **stats_values,
            queue_depth=int(queue_depth),
            recommendations=recommendation_count,
        )

    async def mark_applied(self, recommendation: Recommendation) -> None:
        from app.models import utc_now

        recommendation.status = "applied"
        recommendation.applied_at = utc_now()
        recommendation.error = None
        await self.save_recommendation(recommendation)

    async def mark_failed(self, recommendation: Recommendation, error: str) -> None:
        recommendation.status = "failed"
        recommendation.error = error[:2000]
        await self.save_recommendation(recommendation)

    @staticmethod
    def validate_index_statement(statement: str) -> tuple[bool, str]:
        cleaned = statement.strip()
        if cleaned.endswith(";"):
            cleaned = cleaned[:-1].rstrip()
        if ";" in cleaned or "--" in cleaned or "/*" in cleaned:
            return False, "Only one index statement without comments is allowed"

        pattern = re.compile(
            r"^CREATE\s+INDEX\s+CONCURRENTLY\s+"
            r"(?:IF\s+NOT\s+EXISTS\s+)?"
            r"(?P<index>[a-z_][a-z0-9_]*)\s+ON\s+"
            r"(?:(?P<schema>[a-z_][a-z0-9_]*)\.)?"
            r"(?P<table>orders|users)\s*\((?P<columns>[^)]+)\)$",
            re.IGNORECASE,
        )
        match = pattern.match(cleaned)
        if not match:
            return False, "Index must target orders or users with a simple column list"
        if match.group("schema") and match.group("schema").lower() != "public":
            return False, "Only the public schema is allowed"

        allowed_columns = {
            "orders": {"id", "user_id", "status", "category", "amount", "created_at"},
            "users": {"id", "name", "email", "ssn", "credit_card", "region", "created_at"},
        }
        column_pattern = re.compile(
            r"^(?P<column>[a-z_][a-z0-9_]*)(?:\s+(?P<direction>ASC|DESC))?$",
            re.IGNORECASE,
        )
        columns = [part.strip() for part in match.group("columns").split(",")]
        if not columns or len(columns) > 8:
            return False, "An index must contain between one and eight columns"
        for column_expression in columns:
            column_match = column_pattern.match(column_expression)
            if not column_match:
                return False, f"Unsupported index expression: {column_expression}"
            column = column_match.group("column").lower()
            if column not in allowed_columns[match.group("table").lower()]:
                return False, f"Column {column} is not allowed for this table"
        return True, cleaned

    async def apply_recommendation(self, fingerprint: str) -> tuple[Recommendation, list[str]]:
        recommendation = await self.get_recommendation(fingerprint)
        if recommendation is None:
            raise KeyError(fingerprint)
        if not recommendation.recommended_indexes:
            raise ValueError("Recommendation contains no indexes to apply")

        validated: list[str] = []
        for statement in recommendation.recommended_indexes:
            valid, result = self.validate_index_statement(statement)
            if not valid:
                raise ValueError(f"Unsafe index recommendation rejected: {result}")
            validated.append(result)

        await self._execute_indexes(validated)
        await self.mark_applied(recommendation)
        return recommendation, validated

    async def _execute_indexes(self, statements: list[str]) -> None:
        import asyncio

        import psycopg2

        def execute() -> None:
            connection = psycopg2.connect(self.settings.postgres_dsn)
            try:
                connection.autocommit = True
                with connection.cursor() as cursor:
                    cursor.execute("SET statement_timeout = '60s'")
                    for statement in statements:
                        cursor.execute(statement)
            finally:
                connection.close()

        await asyncio.to_thread(execute)


__all__ = ["RecommendationStore", "ResponseError", "json"]