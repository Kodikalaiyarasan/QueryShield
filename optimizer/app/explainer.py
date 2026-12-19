import json
import logging
import re
from typing import Any

import psycopg2

from app.config import Settings

logger = logging.getLogger(__name__)


def _clean_explain_sql(sql: str) -> str:
    cleaned = sql.strip()
    if cleaned.endswith(";"):
        cleaned = cleaned[:-1].rstrip()
    if not cleaned:
        raise ValueError("Cannot EXPLAIN an empty query")
    if ";" in cleaned:
        raise ValueError("Only a single SQL statement can be explained")
    if not re.match(r"^(?:SELECT|WITH)\b", cleaned, re.IGNORECASE):
        raise ValueError("Only SELECT/WITH queries are eligible for optimization")
    if re.match(r"^EXPLAIN\b", cleaned, re.IGNORECASE):
        raise ValueError("EXPLAIN statements are not re-explained")
    return cleaned


def explain_query(sql: str, settings: Settings) -> dict[str, Any]:
    """Run a bounded, read-only EXPLAIN without exposing write access.

    PostgreSQL versions that require ANALYZE together with BUFFERS are handled
    by retrying with ANALYZE inside the same read-only, timed transaction.
    """
    cleaned = _clean_explain_sql(sql)
    connection = psycopg2.connect(settings.postgres_dsn)

    def run_explain(include_analyze: bool) -> Any:
        options = "ANALYZE, FORMAT JSON, BUFFERS" if include_analyze else "FORMAT JSON, BUFFERS"
        with connection.cursor() as cursor:
            cursor.execute("SET TRANSACTION READ ONLY")
            cursor.execute(f"SET LOCAL statement_timeout = {int(settings.statement_timeout_ms)}")
            cursor.execute(f"EXPLAIN ({options}) {cleaned}")
            row = cursor.fetchone()
        if not row:
            raise ValueError("PostgreSQL returned no EXPLAIN output")
        return row[0]

    try:
        try:
            raw_plan = run_explain(include_analyze=False)
        except psycopg2.Error as exc:
            message = str(exc).upper()
            if "BUFFERS" not in message or "ANALYZE" not in message:
                raise
            connection.rollback()
            logger.info("PostgreSQL requires ANALYZE with BUFFERS; retrying read-only EXPLAIN ANALYZE")
            raw_plan = run_explain(include_analyze=True)

        connection.rollback()
        if isinstance(raw_plan, str):
            raw_plan = json.loads(raw_plan)
        summary, nodes = parse_explain_plan(raw_plan)
        return {"plan_summary": summary, "plan_nodes": nodes, "raw_plan": raw_plan}
    except Exception:
        connection.rollback()
        raise
    finally:
        connection.close()


def _as_plan_root(plan_json: Any) -> dict[str, Any]:
    if isinstance(plan_json, str):
        plan_json = json.loads(plan_json)
    if isinstance(plan_json, list):
        if not plan_json:
            raise ValueError("Empty EXPLAIN JSON")
        plan_json = plan_json[0]
    if not isinstance(plan_json, dict):
        raise ValueError("Unexpected EXPLAIN JSON shape")
    if isinstance(plan_json.get("Plan"), dict):
        return plan_json["Plan"]
    if "Node Type" in plan_json:
        return plan_json
    raise ValueError("EXPLAIN JSON does not contain a Plan node")


def parse_explain_plan(plan_json: Any) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    """Extract optimizer-relevant details from PostgreSQL EXPLAIN JSON."""
    root = _as_plan_root(plan_json)
    nodes: list[dict[str, Any]] = []

    def visit(node: dict[str, Any], depth: int = 0) -> None:
        extracted = {
            "node_type": node.get("Node Type", "Unknown"),
            "relation_name": node.get("Relation Name"),
            "alias": node.get("Alias"),
            "index_name": node.get("Index Name"),
            "join_type": node.get("Join Type"),
            "total_cost": float(node.get("Total Cost", 0.0) or 0.0),
            "startup_cost": float(node.get("Startup Cost", 0.0) or 0.0),
            "plan_rows": int(node.get("Plan Rows", 0) or 0),
            "plan_width": int(node.get("Plan Width", 0) or 0),
            "filter": node.get("Filter"),
            "index_cond": node.get("Index Cond"),
            "sort_key": node.get("Sort Key"),
            "shared_hit_blocks": int(node.get("Shared Hit Blocks", 0) or 0),
            "shared_read_blocks": int(node.get("Shared Read Blocks", 0) or 0),
            "depth": depth,
        }
        nodes.append(extracted)
        for child in node.get("Plans", []) or []:
            if isinstance(child, dict):
                visit(child, depth + 1)

    visit(root)

    seq_scan_tables = [
        str(node["relation_name"])
        for node in nodes
        if node["node_type"] == "Seq Scan" and node.get("relation_name")
    ]
    sort_keys = [
        key
        for node in nodes
        if node["node_type"] == "Sort" and node.get("sort_key")
        for key in (node["sort_key"] if isinstance(node["sort_key"], list) else [node["sort_key"]])
    ]
    filters = [str(node["filter"]) for node in nodes if node.get("filter")]
    indexes_used = [str(node["index_name"]) for node in nodes if node.get("index_name")]

    summary = {
        "root_node_type": root.get("Node Type", "Unknown"),
        "total_cost": float(root.get("Total Cost", 0.0) or 0.0),
        "plan_rows": int(root.get("Plan Rows", 0) or 0),
        "plan_width": int(root.get("Plan Width", 0) or 0),
        "node_count": len(nodes),
        "seq_scan_count": sum(1 for node in nodes if node["node_type"] == "Seq Scan"),
        "seq_scan_tables": sorted(set(seq_scan_tables)),
        "sort_count": sum(1 for node in nodes if node["node_type"] == "Sort"),
        "sort_keys": sort_keys,
        "filters": filters,
        "indexes_used": sorted(set(indexes_used)),
        "shared_hit_blocks": sum(int(node["shared_hit_blocks"]) for node in nodes),
        "shared_read_blocks": sum(int(node["shared_read_blocks"]) for node in nodes),
    }
    return summary, nodes