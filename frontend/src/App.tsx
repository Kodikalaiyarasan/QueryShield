import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  Activity,
  ArrowRight,
  Ban,
  CheckCircle2,
  Clock3,
  Cpu,
  Database,
  FileSearch,
  Gauge,
  Layers3,
  LockKeyhole,
  RefreshCw,
  Search,
  Server,
  ShieldAlert,
  ShieldCheck,
  Sparkles,
  Timer,
  X,
  Zap,
} from "lucide-react";
import Sidebar, { type View } from "./components/Sidebar";
import StatCard from "./components/StatCard";
import RecommendationTable from "./components/RecommendationTable";
import RecommendationDrawer from "./components/RecommendationDrawer";
import ApplyDialog from "./components/ApplyDialog";
import { applyRecommendation, getHealth, getRecommendations, getStats } from "./api";
import type { Health, Recommendation, Stats } from "./types";
import { formatNumber, timeAgo } from "./format";

const emptyStats: Stats = {
  total_queries: 0,
  blocked_pii: 0,
  blocked_full_scans: 0,
  slow_queries_queued: 0,
  cache_hits: 0,
  deduped_llm_calls: 0,
  rate_limited: 0,
  queue_depth: 0,
  recommendations: 0,
};

const viewCopy: Record<View, { title: string; subtitle: string }> = {
  overview: {
    title: "Operations overview",
    subtitle: "Live policy enforcement, query traffic, and optimization health",
  },
  recommendations: {
    title: "Optimization recommendations",
    subtitle: "Review real EXPLAIN evidence and apply safe index changes",
  },
  guardrails: {
    title: "Security guardrails",
    subtitle: "The policy controls enforced by the C++ data plane",
  },
};

interface Toast {
  message: string;
  tone: "success" | "error";
}

export default function App() {
  const [activeView, setActiveView] = useState<View>("overview");
  const [health, setHealth] = useState<Health | null>(null);
  const [stats, setStats] = useState<Stats>(emptyStats);
  const [recommendations, setRecommendations] = useState<Recommendation[]>([]);
  const [selected, setSelected] = useState<Recommendation | null>(null);
  const [applyTarget, setApplyTarget] = useState<Recommendation | null>(null);
  const [applying, setApplying] = useState(false);
  const [loading, setLoading] = useState(true);
  const [refreshing, setRefreshing] = useState(false);
  const [autoRefresh, setAutoRefresh] = useState(true);
  const [lastRefresh, setLastRefresh] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [toast, setToast] = useState<Toast | null>(null);
  const inFlight = useRef(false);

  const load = useCallback(async (background = false) => {
    if (inFlight.current) return;
    inFlight.current = true;
    if (background) setRefreshing(true);
    try {
      const [nextHealth, nextStats, nextRecommendations] = await Promise.all([
        getHealth(),
        getStats(),
        getRecommendations(250),
      ]);
      setHealth(nextHealth);
      setStats(nextStats);
      setRecommendations(nextRecommendations);
      setLastRefresh(new Date().toISOString());
      setError(null);
    } catch (caught) {
      setError(caught instanceof Error ? caught.message : "Could not reach the optimizer API");
    } finally {
      setLoading(false);
      setRefreshing(false);
      inFlight.current = false;
    }
  }, []);

  useEffect(() => {
    void load();
  }, [load]);

  useEffect(() => {
    if (!autoRefresh) return;
    const interval = window.setInterval(() => void load(true), 5000);
    return () => window.clearInterval(interval);
  }, [autoRefresh, load]);

  useEffect(() => {
    if (!toast) return;
    const timeout = window.setTimeout(() => setToast(null), 4500);
    return () => window.clearTimeout(timeout);
  }, [toast]);

  const handleApply = async () => {
    if (!applyTarget) return;
    setApplying(true);
    try {
      const result = await applyRecommendation(applyTarget.fingerprint);
      setToast({
        message: `${result.applied_indexes.length} index statement${
          result.applied_indexes.length === 1 ? "" : "s"
        } applied successfully`,
        tone: "success",
      });
      setApplyTarget(null);
      setSelected(null);
      await load(true);
    } catch (caught) {
      setToast({
        message: caught instanceof Error ? caught.message : "Index application failed",
        tone: "error",
      });
    } finally {
      setApplying(false);
    }
  };

  return (
    <div className="app-shell">
      <Sidebar activeView={activeView} onNavigate={setActiveView} health={health} />
      <main className="main-content">
        <header className="topbar">
          <div>
            <div className="breadcrumb">QUERYSHIELD / {activeView.toUpperCase()}</div>
            <h1>{viewCopy[activeView].title}</h1>
            <p>{viewCopy[activeView].subtitle}</p>
          </div>
          <div className="topbar-actions">
            <button
              type="button"
              className={`auto-refresh ${autoRefresh ? "enabled" : ""}`}
              onClick={() => setAutoRefresh((value) => !value)}
              title="Toggle automatic refresh"
            >
              <span className="status-dot" />
              {autoRefresh ? "Live · 5s" : "Paused"}
            </button>
            <button
              type="button"
              className="secondary-button refresh-button"
              onClick={() => void load(true)}
              disabled={refreshing}
            >
              <RefreshCw size={16} className={refreshing ? "spin" : ""} />
              Refresh
            </button>
          </div>
        </header>

        {error && (
          <div className="connection-banner">
            <ShieldAlert size={19} />
            <div>
              <strong>Optimizer API unavailable</strong>
              <span>{error}</span>
            </div>
            <button type="button" onClick={() => void load()}>
              Retry <ArrowRight size={15} />
            </button>
          </div>
        )}

        {loading ? (
          <LoadingState />
        ) : (
          <>
            {activeView === "overview" && (
              <Overview
                health={health}
                stats={stats}
                recommendations={recommendations}
                onSelect={setSelected}
                onViewAll={() => setActiveView("recommendations")}
                lastRefresh={lastRefresh}
              />
            )}
            {activeView === "recommendations" && (
              <RecommendationsView
                recommendations={recommendations}
                onSelect={setSelected}
              />
            )}
            {activeView === "guardrails" && <GuardrailsView stats={stats} />}
          </>
        )}
      </main>

      {selected && (
        <RecommendationDrawer
          recommendation={selected}
          onClose={() => setSelected(null)}
          onApply={setApplyTarget}
          onCopied={(message) => setToast({ message, tone: "success" })}
        />
      )}
      {applyTarget && (
        <ApplyDialog
          recommendation={applyTarget}
          applying={applying}
          onClose={() => !applying && setApplyTarget(null)}
          onConfirm={() => void handleApply()}
        />
      )}
      {toast && (
        <div className={`toast toast-${toast.tone}`}>
          {toast.tone === "success" ? <CheckCircle2 size={19} /> : <ShieldAlert size={19} />}
          <span>{toast.message}</span>
          <button type="button" onClick={() => setToast(null)} aria-label="Dismiss notification">
            <X size={15} />
          </button>
        </div>
      )}
    </div>
  );
}

function LoadingState() {
  return (
    <div className="loading-grid">
      {Array.from({ length: 6 }, (_, index) => (
        <div className="skeleton-card" key={index}>
          <div className="skeleton skeleton-short" />
          <div className="skeleton skeleton-value" />
          <div className="skeleton skeleton-line" />
        </div>
      ))}
    </div>
  );
}

interface OverviewProps {
  health: Health | null;
  stats: Stats;
  recommendations: Recommendation[];
  onSelect: (recommendation: Recommendation) => void;
  onViewAll: () => void;
  lastRefresh: string | null;
}

function Overview({
  health,
  stats,
  recommendations,
  onSelect,
  onViewAll,
  lastRefresh,
}: OverviewProps) {
  const healthy = health?.status === "ok";
  const recent = recommendations.slice(0, 5);
  const services = [
    { label: "PostgreSQL", state: health?.postgres === "ok", icon: Database },
    { label: "Redis", state: health?.redis === "ok", icon: Layers3 },
    { label: "Worker", state: health?.worker === "running", icon: Cpu },
  ];

  return (
    <div className="view-stack">
      <section className="health-strip">
        <div className="health-summary">
          <div className={`health-emblem ${healthy ? "healthy" : "degraded"}`}>
            <ShieldCheck size={26} />
          </div>
          <div>
            <div className="health-title">
              {healthy ? "Protected and operational" : "Attention required"}
            </div>
            <div className="health-subtitle">
              {healthy
                ? "The data plane is enforcing policy and the optimizer is ready."
                : "One or more QueryShield dependencies is unavailable."}
            </div>
          </div>
        </div>
        <div className="service-list">
          {services.map((service) => {
            const Icon = service.icon;
            return (
              <div className="service-pill" key={service.label}>
                <Icon size={15} />
                <span>{service.label}</span>
                <span className={`service-dot ${service.state ? "up" : "down"}`} />
              </div>
            );
          })}
        </div>
      </section>

      <section className="stats-grid">
        <StatCard
          label="TOTAL QUERIES"
          value={formatNumber(stats.total_queries)}
          detail="Observed by the proxy"
          icon={Activity}
          tone="cyan"
        />
        <StatCard
          label="PII BLOCKED"
          value={formatNumber(stats.blocked_pii)}
          detail="Sensitive column access"
          icon={LockKeyhole}
          tone="rose"
        />
        <StatCard
          label="FULL SCANS BLOCKED"
          value={formatNumber(stats.blocked_full_scans)}
          detail="Unbounded table access"
          icon={ShieldAlert}
          tone="amber"
        />
        <StatCard
          label="SLOW QUERIES"
          value={formatNumber(stats.slow_queries_queued)}
          detail={`${formatNumber(stats.queue_depth)} currently queued`}
          icon={Timer}
          tone="violet"
        />
        <StatCard
          label="CACHE HITS"
          value={formatNumber(stats.cache_hits)}
          detail="Guardrail decisions reused"
          icon={Zap}
          tone="blue"
        />
        <StatCard
          label="LLM CALLS DEDUPED"
          value={formatNumber(stats.deduped_llm_calls)}
          detail="Duplicate analysis avoided"
          icon={Sparkles}
          tone="emerald"
        />
      </section>

      <section className="overview-grid">
        <article className="panel protection-panel">
          <div className="panel-header">
            <div>
              <div className="panel-eyebrow">POLICY ENFORCEMENT</div>
              <h2>Protection activity</h2>
            </div>
            <ShieldCheck size={20} />
          </div>
          <div className="protection-list">
            <div className="protection-row">
              <div className="protection-icon rose"><LockKeyhole size={18} /></div>
              <div>
                <strong>PII exfiltration prevented</strong>
                <span>Direct and wildcard access to sensitive columns</span>
              </div>
              <b>{formatNumber(stats.blocked_pii)}</b>
            </div>
            <div className="protection-row">
              <div className="protection-icon amber"><ShieldAlert size={18} /></div>
              <div>
                <strong>Unbounded scans stopped</strong>
                <span>Protected large-table wildcard queries</span>
              </div>
              <b>{formatNumber(stats.blocked_full_scans)}</b>
            </div>
            <div className="protection-row">
              <div className="protection-icon violet"><Ban size={18} /></div>
              <div>
                <strong>Rate-limit rejections</strong>
                <span>Atomic per-client Redis token buckets</span>
              </div>
              <b>{formatNumber(stats.rate_limited)}</b>
            </div>
          </div>
        </article>

        <article className="panel optimizer-panel">
          <div className="panel-header">
            <div>
              <div className="panel-eyebrow">ASYNC CONTROL PLANE</div>
              <h2>Optimizer status</h2>
            </div>
            <Sparkles size={20} />
          </div>
          <div className="optimizer-body">
            <div className="optimizer-mode">
              <div className={`mode-icon ${health?.bedrock_mode === "aws" ? "aws" : "local"}`}>
                {health?.bedrock_mode === "aws" ? <Server size={22} /> : <Cpu size={22} />}
              </div>
              <div>
                <strong>
                  {health?.bedrock_mode === "aws" ? "Amazon Bedrock" : "Deterministic local analysis"}
                </strong>
                <span>{health?.bedrock_model_id ?? "amazon.ergo-v1:0"}</span>
              </div>
            </div>
            <div className="optimizer-metrics">
              <div>
                <span>Queue depth</span>
                <strong>{formatNumber(stats.queue_depth)}</strong>
              </div>
              <div>
                <span>Recommendations</span>
                <strong>{formatNumber(stats.recommendations)}</strong>
              </div>
              <div>
                <span>Processed</span>
                <strong>{formatNumber(health?.processed_queries)}</strong>
              </div>
            </div>
            <div className="last-refresh">
              <Clock3 size={14} />
              Last refreshed {timeAgo(lastRefresh)}
            </div>
          </div>
        </article>
      </section>

      <section className="panel recommendations-panel">
        <div className="panel-header table-panel-header">
          <div>
            <div className="panel-eyebrow">ASYNC CONTROL PLANE</div>
            <h2>Recent recommendations</h2>
          </div>
          <button type="button" className="text-button" onClick={onViewAll}>
            View all <ArrowRight size={15} />
          </button>
        </div>
        <RecommendationTable recommendations={recent} onSelect={onSelect} compact />
      </section>
    </div>
  );
}

interface RecommendationsViewProps {
  recommendations: Recommendation[];
  onSelect: (recommendation: Recommendation) => void;
}

function RecommendationsView({ recommendations, onSelect }: RecommendationsViewProps) {
  const [search, setSearch] = useState("");
  const [status, setStatus] = useState("all");
  const [impact, setImpact] = useState("all");

  const filtered = useMemo(() => {
    const query = search.trim().toLowerCase();
    return recommendations.filter((recommendation) => {
      const matchesSearch =
        !query ||
        recommendation.sql.toLowerCase().includes(query) ||
        recommendation.fingerprint.toLowerCase().includes(query) ||
        recommendation.root_cause.toLowerCase().includes(query);
      const matchesStatus = status === "all" || recommendation.status === status;
      const matchesImpact = impact === "all" || recommendation.estimated_impact === impact;
      return matchesSearch && matchesStatus && matchesImpact;
    });
  }, [impact, recommendations, search, status]);

  return (
    <div className="view-stack">
      <section className="panel recommendations-panel full-panel">
        <div className="filter-bar">
          <label className="search-box">
            <Search size={17} />
            <input
              value={search}
              onChange={(event) => setSearch(event.target.value)}
              placeholder="Search SQL, fingerprint, or root cause…"
              aria-label="Search recommendations"
            />
            {search && (
              <button type="button" onClick={() => setSearch("")} aria-label="Clear search">
                <X size={15} />
              </button>
            )}
          </label>
          <select value={status} onChange={(event) => setStatus(event.target.value)} aria-label="Filter status">
            <option value="all">All statuses</option>
            <option value="pending">Pending</option>
            <option value="applied">Applied</option>
            <option value="failed">Failed</option>
          </select>
          <select value={impact} onChange={(event) => setImpact(event.target.value)} aria-label="Filter impact">
            <option value="all">All impacts</option>
            <option value="HIGH">High impact</option>
            <option value="MEDIUM">Medium impact</option>
            <option value="LOW">Low impact</option>
          </select>
          <div className="result-count">{filtered.length} results</div>
        </div>
        <RecommendationTable recommendations={filtered} onSelect={onSelect} />
      </section>
    </div>
  );
}

function GuardrailsView({ stats }: { stats: Stats }) {
  const policies = [
    {
      icon: LockKeyhole,
      tone: "rose",
      title: "PII leak protection",
      description:
        "Blocks direct and wildcard reads of ssn, credit_card, and password_hash. Allows safe aggregates, configured masking functions, and allow-listed fingerprints.",
      code: "SQLSTATE 42501",
      value: stats.blocked_pii,
    },
    {
      icon: ShieldAlert,
      tone: "amber",
      title: "Unbounded scan prevention",
      description:
        "Blocks unbounded wildcard projections against protected orders and users tables before they reach PostgreSQL.",
      code: "SQLSTATE 54000",
      value: stats.blocked_full_scans,
    },
    {
      icon: Ban,
      tone: "violet",
      title: "Destructive write safety",
      description:
        "Rejects DELETE statements without WHERE and UPDATE statements without a scoped WHERE clause.",
      code: "SQLSTATE 42501",
      value: null,
    },
    {
      icon: Gauge,
      tone: "cyan",
      title: "Atomic rate limiting",
      description:
        "A Redis Lua token bucket enforces per-client request rates without race conditions between proxy connections.",
      code: "SQLSTATE 53300",
      value: stats.rate_limited,
    },
    {
      icon: FileSearch,
      tone: "blue",
      title: "SQL fingerprinting",
      description:
        "Normalizes whitespace and replaces string, numeric, dollar-quoted, and positional literals before SHA-256 hashing.",
      code: "SHA-256",
      value: null,
    },
    {
      icon: ShieldCheck,
      tone: "emerald",
      title: "Authentication passthrough",
      description:
        "Handles SSLRequest negotiation and forwards PostgreSQL authentication, including SCRAM-SHA-256, without terminating client credentials.",
      code: "PG v3",
      value: null,
    },
  ];

  return (
    <div className="view-stack">
      <section className="guardrail-grid">
        {policies.map((policy) => {
          const Icon = policy.icon;
          return (
            <article className="panel policy-card" key={policy.title}>
              <div className="policy-card-top">
                <span className={`policy-icon ${policy.tone}`}>
                  <Icon size={21} />
                </span>
                <code>{policy.code}</code>
              </div>
              <h2>{policy.title}</h2>
              <p>{policy.description}</p>
              {policy.value !== null && (
                <div className="policy-counter">
                  <strong>{formatNumber(policy.value)}</strong>
                  <span>blocked or rejected</span>
                </div>
              )}
            </article>
          );
        })}
      </section>
    </div>
  );
}