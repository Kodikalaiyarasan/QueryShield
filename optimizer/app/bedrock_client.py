import json
import logging
import re
from typing import Any

import boto3
from botocore.config import Config as BotoConfig
from botocore.exceptions import BotoCoreError, ClientError

from app.config import Settings
from app.models import OptimizationAdvice

logger = logging.getLogger(__name__)


class BedrockInvocationError(RuntimeError):
    pass


class BedrockOptimizer:
    """Amazon Bedrock client plus deterministic local plan analysis.

    The boto3 implementation is used whenever MOCK_BEDROCK=false. The local
    analyzer intentionally produces the same strict advice schema so the worker
    and API behave identically without AWS access.
    """

    def __init__(self, settings: Settings, client: Any | None = None):
        self.settings = settings
        self._client = client
        self.last_analysis_source = "rules" if settings.mock_bedrock else "bedrock"
        if not settings.mock_bedrock and self._client is None:
            session_kwargs: dict[str, Any] = {}
            if settings.aws_access_key_id:
                session_kwargs["aws_access_key_id"] = settings.aws_access_key_id
            if settings.aws_secret_access_key:
                session_kwargs["aws_secret_access_key"] = settings.aws_secret_access_key
            if settings.aws_session_token:
                session_kwargs["aws_session_token"] = settings.aws_session_token
            session = boto3.Session(**session_kwargs)
            self._client = session.client(
                "bedrock-runtime",
                region_name=settings.aws_region,
                config=BotoConfig(
                    connect_timeout=10,
                    read_timeout=60,
                    retries={"max_attempts": 3, "mode": "standard"},
                ),
            )

    def analyze(self, sql: str, plan_summary: dict[str, Any], plan_nodes: list[dict[str, Any]]) -> OptimizationAdvice:
        if self.settings.mock_bedrock:
            self.last_analysis_source = "rules"
            return rule_based_analysis(sql, plan_summary, plan_nodes)
        try:
            advice = self._analyze_with_bedrock(sql, plan_summary, plan_nodes)
            self.last_analysis_source = "bedrock"
            return advice
        except (BedrockInvocationError, ClientError, BotoCoreError, ValueError, KeyError, json.JSONDecodeError) as exc:
            logger.exception("Bedrock analysis failed; using deterministic plan analysis: %s", exc)
            self.last_analysis_source = "rules"
            return rule_based_analysis(sql, plan_summary, plan_nodes)

    def _analyze_with_bedrock(
        self, sql: str, plan_summary: dict[str, Any], plan_nodes: list[dict[str, Any]]
    ) -> OptimizationAdvice:
        if self._client is None:
            raise BedrockInvocationError("Bedrock runtime client is not configured")

        prompt = self._build_prompt(sql, plan_summary, plan_nodes)
        payloads = [
            {
                "anthropic_version": "bedrock-2023-05-31",
                "max_tokens": 1400,
                "temperature": 0.1,
                "messages": [
                    {"role": "user", "content": [{"type": "text", "text": prompt}]}
                ],
            },
            {
                "messages": [{"role": "user", "content": [{"text": prompt}]}],
                "inferenceConfig": {"maxTokens": 1400, "temperature": 0.1},
            },
        ]

        response = None
        last_error: Exception | None = None
        for index, payload in enumerate(payloads):
            try:
                response = self._client.invoke_model(
                    modelId=self.settings.bedrock_model_id,
                    contentType="application/json",
                    accept="application/json",
                    body=json.dumps(payload),
                )
                break
            except ClientError as exc:
                last_error = exc
                error_code = str(exc.response.get("Error", {}).get("Code", ""))
                if index == 0 and "Validation" in error_code:
                    continue
                raise BedrockInvocationError(str(exc)) from exc
            except (BotoCoreError, OSError) as exc:
                last_error = exc
                raise BedrockInvocationError(str(exc)) from exc

        if response is None:
            raise BedrockInvocationError(str(last_error) if last_error else "No Bedrock response")

        try:
            body = json.loads(response["body"].read())
        except (KeyError, TypeError, json.JSONDecodeError) as exc:
            raise BedrockInvocationError("Invalid Bedrock response body") from exc

        text = self._extract_text(body)
        advice_json = self._extract_json(text)
        return OptimizationAdvice.model_validate(advice_json)

    @staticmethod
    def _build_prompt(
        sql: str, plan_summary: dict[str, Any], plan_nodes: list[dict[str, Any]]
    ) -> str:
        compact_nodes = plan_nodes[:40]
        return f"""You are QueryShield, a PostgreSQL 16 query optimization expert.
Analyze the SQL and its real EXPLAIN plan. Return ONLY one valid JSON object, no markdown,
with exactly these keys:
- root_cause: string
- recommended_indexes: array of safe CREATE INDEX CONCURRENTLY statements
- rewritten_sql: string containing a semantically equivalent optimized SELECT
- reasoning: string
- estimated_impact: one of HIGH, MEDIUM, LOW

Rules:
- Only recommend indexes on public.orders or public.users.
- Use simple columns only, no expressions, functions, subqueries, or semicolons inside.
- Always use: CREATE INDEX CONCURRENTLY IF NOT EXISTS index_name ON public.orders (col1, col2)
- At most 4 columns per index; equality columns first, then ORDER BY columns.
- orders columns: id, user_id, status, category, amount, created_at
- users columns: id, name, email, ssn, credit_card, region, created_at
- Never select or expose ssn or credit_card in rewritten_sql.
- If the plan is already efficient, return an empty recommended_indexes array.

SQL:
{sql}

PLAN SUMMARY:
{json.dumps(plan_summary, default=str)}

PLAN NODES:
{json.dumps(compact_nodes, default=str)}
"""

    @staticmethod
    def _extract_text(body: dict[str, Any]) -> str:
        content = body.get("content")
        if isinstance(content, list):
            texts = [
                str(block.get("text", ""))
                for block in content
                if isinstance(block, dict) and block.get("type", "text") == "text"
            ]
            if texts:
                return "\n".join(texts)
        if isinstance(content, str):
            return content

        output = body.get("output")
        if isinstance(output, dict):
            message = output.get("message", {})
            message_content = message.get("content", []) if isinstance(message, dict) else []
            if isinstance(message_content, list):
                texts = [
                    str(block.get("text", ""))
                    for block in message_content
                    if isinstance(block, dict) and "text" in block
                ]
                if texts:
                    return "\n".join(texts)

        for key in ("completion", "generation", "text"):
            if isinstance(body.get(key), str):
                return str(body[key])
        results = body.get("results")
        if isinstance(results, list) and results and isinstance(results[0], dict):
            if isinstance(results[0].get("outputText"), str):
                return str(results[0]["outputText"])
        raise BedrockInvocationError("Bedrock response did not contain generated text")

    @staticmethod
    def _extract_json(text: str) -> dict[str, Any]:
        cleaned = text.strip()
        if cleaned.startswith("```"):
            cleaned = re.sub(r"^```(?:json)?\s*", "", cleaned, flags=re.IGNORECASE)
            cleaned = re.sub(r"\s*```$", "", cleaned)
        try:
            parsed = json.loads(cleaned)
        except json.JSONDecodeError:
            start = cleaned.find("{")
            end = cleaned.rfind("}")
            if start < 0 or end <= start:
                raise BedrockInvocationError("Bedrock output did not contain a JSON object")
            parsed = json.loads(cleaned[start : end + 1])
        if not isinstance(parsed, dict):
            raise BedrockInvocationError("Bedrock JSON output is not an object")
        return parsed


def rule_based_analysis(
    sql: str, plan_summary: dict[str, Any], plan_nodes: list[dict[str, Any]]
) -> OptimizationAdvice:
    """Deterministically turn real EXPLAIN evidence into safe index DDL."""
    lowered = " ".join(sql.lower().split())
    table = "orders" if re.search(r"\borders\b", lowered) else (
        "users" if re.search(r"\busers\b", lowered) else None
    )
    if table is None:
        return OptimizationAdvice(
            root_cause="No optimizable orders/users table reference was found.",
            recommended_indexes=[],
            rewritten_sql=sql,
            reasoning="The query does not match QueryShield's local index-synthesis rules.",
            estimated_impact="LOW",
        )

    allowed_columns = {
        "orders": ["status", "category", "user_id", "created_at", "amount"],
        "users": ["region", "created_at", "email", "name"],
    }[table]

    equality_columns: list[str] = []
    for column in allowed_columns:
        if re.search(rf"\b{column}\s*=\s*(?:'[^']*'|\$\d+|\?|\d+)", lowered):
            equality_columns.append(column)

    order_columns: list[tuple[str, str]] = []
    order_match = re.search(r"\border\s+by\s+(.+?)(?:\blimit\b|$)", lowered)
    if order_match:
        order_clause = order_match.group(1)
        for column in allowed_columns:
            match = re.search(rf"\b{column}\b(?:\s+(asc|desc))?", order_clause)
            if match:
                order_columns.append((column, (match.group(1) or "asc").upper()))

    filter_columns: list[str] = []
    for node in plan_nodes:
        filter_text = str(node.get("filter") or "").lower()
        for column in allowed_columns:
            if re.search(rf"\b{column}\b", filter_text) and column not in filter_columns:
                filter_columns.append(column)

    indexed_columns: list[tuple[str, str | None]] = []
    for column in equality_columns:
        if column != "id":
            indexed_columns.append((column, None))
    for column in filter_columns:
        if column not in [item[0] for item in indexed_columns] and column not in {"amount"}:
            indexed_columns.append((column, None))
    for column, direction in order_columns:
        existing = [item[0] for item in indexed_columns]
        if column in existing:
            indexed_columns = [
                (name, direction if name == column else item_direction)
                for name, item_direction in indexed_columns
            ]
        else:
            indexed_columns.append((column, direction))

    indexed_columns = indexed_columns[:4]
    seq_scan_count = int(plan_summary.get("seq_scan_count", 0) or 0)
    sort_count = int(plan_summary.get("sort_count", 0) or 0)
    total_cost = float(plan_summary.get("total_cost", 0.0) or 0.0)

    recommended_indexes: list[str] = []
    if indexed_columns and (seq_scan_count > 0 or sort_count > 0):
        column_sql = ", ".join(
            column + (f" {direction}" if direction else "")
            for column, direction in indexed_columns
        )
        index_name = f"idx_{table}_" + "_".join(column for column, _ in indexed_columns)
        if len(index_name) > 55:
            index_name = index_name[:55]
        recommended_indexes.append(
            f"CREATE INDEX CONCURRENTLY IF NOT EXISTS {index_name} "
            f"ON public.{table} ({column_sql})"
        )

    causes: list[str] = []
    if seq_scan_count:
        tables = ", ".join(plan_summary.get("seq_scan_tables", []) or [table])
        causes.append(f"Sequential scan on {tables} reads rows before filtering")
    if sort_count:
        causes.append("an explicit Sort node is required for the requested ordering")
    if not causes:
        causes.append("the plan does not expose a sequential scan or sort bottleneck")

    if seq_scan_count and total_cost >= 1000:
        impact = "HIGH"
    elif seq_scan_count or sort_count:
        impact = "MEDIUM"
    else:
        impact = "LOW"

    if recommended_indexes:
        reasoning = (
            f"EXPLAIN reports {seq_scan_count} Seq Scan node(s), {sort_count} Sort node(s), "
            f"and total cost {total_cost:.2f}. A composite index led by equality/filter "
            "columns and followed by ORDER BY columns can reduce rows read and avoid the sort."
        )
    else:
        reasoning = (
            f"EXPLAIN total cost is {total_cost:.2f}. No safe composite index could be "
            "derived from the available filter and ordering columns."
        )

    return OptimizationAdvice(
        root_cause="; ".join(causes).capitalize() + ".",
        recommended_indexes=recommended_indexes,
        rewritten_sql=sql,
        reasoning=reasoning,
        estimated_impact=impact,
    )