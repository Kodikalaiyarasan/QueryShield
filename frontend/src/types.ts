export type Impact = "HIGH" | "MEDIUM" | "LOW";
export type RecommendationStatus = "pending" | "applied" | "failed";
export type AnalysisSource = "bedrock" | "rules" | "error";

export interface PlanNode {
  node_type: string;
  relation_name?: string | null;
  alias?: string | null;
  index_name?: string | null;
  total_cost: number;
  plan_rows: number;
  filter?: string | null;
  index_cond?: string | null;
  sort_key?: string[] | string | null;
  depth: number;
}

export interface PlanSummary {
  root_node_type?: string;
  total_cost?: number;
  plan_rows?: number;
  node_count?: number;
  seq_scan_count?: number;
  seq_scan_tables?: string[];
  sort_count?: number;
  sort_keys?: string[];
  filters?: string[];
  indexes_used?: string[];
  shared_hit_blocks?: number;
  shared_read_blocks?: number;
}

export interface Recommendation {
  fingerprint: string;
  sql: string;
  latency_ms: number;
  root_cause: string;
  recommended_indexes: string[];
  rewritten_sql: string;
  reasoning: string;
  estimated_impact: Impact;
  total_cost: number;
  plan_rows: number;
  plan_summary: PlanSummary;
  plan_nodes: PlanNode[];
  status: RecommendationStatus;
  created_at: string;
  applied_at?: string | null;
  error?: string | null;
  analysis_source: AnalysisSource;
}

export interface Stats {
  total_queries: number;
  blocked_pii: number;
  blocked_full_scans: number;
  slow_queries_queued: number;
  cache_hits: number;
  deduped_llm_calls: number;
  rate_limited: number;
  queue_depth: number;
  recommendations: number;
}

export interface Health {
  status: "ok" | "degraded";
  redis: "ok" | "unavailable";
  postgres: "ok" | "unavailable";
  worker: "running" | "stopped";
  bedrock_mode: "mock" | "aws";
  bedrock_model_id: string;
  processed_queries: number;
  last_error: string | null;
}

export interface ApplyResult {
  fingerprint: string;
  status: string;
  applied_indexes: string[];
  applied_at?: string | null;
}