from datetime import datetime, timezone
from typing import Any, Literal

from pydantic import BaseModel, Field


def utc_now() -> datetime:
    return datetime.now(timezone.utc)


class SlowQuery(BaseModel):
    fingerprint: str = Field(min_length=64, max_length=64)
    sql: str = Field(min_length=1)
    latency_ms: float = Field(ge=0)
    timestamp: float


class OptimizationAdvice(BaseModel):
    root_cause: str
    recommended_indexes: list[str] = Field(default_factory=list)
    rewritten_sql: str
    reasoning: str
    estimated_impact: Literal["HIGH", "MEDIUM", "LOW"]


class Recommendation(OptimizationAdvice):
    fingerprint: str
    sql: str
    latency_ms: float
    total_cost: float = 0.0
    plan_rows: int = 0
    plan_summary: dict[str, Any] = Field(default_factory=dict)
    plan_nodes: list[dict[str, Any]] = Field(default_factory=list)
    status: Literal["pending", "applied", "failed"] = "pending"
    created_at: datetime = Field(default_factory=utc_now)
    applied_at: datetime | None = None
    error: str | None = None
    analysis_source: Literal["bedrock", "rules", "error"] = "rules"


class Stats(BaseModel):
    total_queries: int = 0
    blocked_pii: int = 0
    blocked_full_scans: int = 0
    slow_queries_queued: int = 0
    cache_hits: int = 0
    deduped_llm_calls: int = 0
    rate_limited: int = 0
    queue_depth: int = 0
    recommendations: int = 0


class ApplyResult(BaseModel):
    fingerprint: str
    status: str
    applied_indexes: list[str]
    applied_at: datetime | None = None