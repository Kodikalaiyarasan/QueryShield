import { useEffect } from "react";
import { createPortal } from "react-dom";
import {
  AlertTriangle,
  Check,
  CheckCircle2,
  Clock3,
  Copy,
  Database,
  ShieldAlert,
  X,
} from "lucide-react";
import type { Recommendation } from "../types";
import { copyText } from "../api";
import {
  formatCost,
  formatDate,
  formatLatency,
  shortFingerprint,
  statusLabel,
} from "../format";

interface RecommendationDrawerProps {
  recommendation: Recommendation;
  onClose: () => void;
  onApply: (recommendation: Recommendation) => void;
  onCopied: (message: string) => void;
}

export default function RecommendationDrawer({
  recommendation,
  onClose,
  onApply,
  onCopied,
}: RecommendationDrawerProps) {
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") onClose();
    };
    document.addEventListener("keydown", onKeyDown);
    document.body.style.overflow = "hidden";
    return () => {
      document.removeEventListener("keydown", onKeyDown);
      document.body.style.overflow = "";
    };
  }, [onClose]);

  const summary = recommendation.plan_summary;
  const canApply = recommendation.recommended_indexes.length > 0;

  const copy = async (value: string, label: string) => {
    try {
      await copyText(value);
      onCopied(`${label} copied to clipboard`);
    } catch {
      onCopied("Clipboard access was unavailable");
    }
  };

  return createPortal(
    <div className="drawer-backdrop" onMouseDown={onClose}>
      <aside className="drawer" onMouseDown={(event) => event.stopPropagation()}>
        <header className="drawer-header">
          <div>
            <div className="drawer-eyebrow">OPTIMIZATION RECOMMENDATION</div>
            <div className="drawer-title-row">
              <h2>{shortFingerprint(recommendation.fingerprint)}</h2>
              <span className={`status-badge status-${recommendation.status}`}>
                <span className="status-dot" />
                {statusLabel(recommendation.status)}
              </span>
            </div>
          </div>
          <button type="button" className="icon-button large" onClick={onClose} aria-label="Close">
            <X size={20} />
          </button>
        </header>

        <div className="drawer-content">
          <section className="detail-hero">
            <div className={`impact-orb impact-${recommendation.estimated_impact.toLowerCase()}`}>
              <ShieldAlert size={24} />
            </div>
            <div>
              <div className="detail-kicker">
                {recommendation.estimated_impact} IMPACT · {recommendation.analysis_source.toUpperCase()} ANALYSIS
              </div>
              <h3>{recommendation.root_cause}</h3>
              <p>{recommendation.reasoning}</p>
            </div>
          </section>

          {recommendation.error && (
            <div className="error-banner">
              <AlertTriangle size={18} />
              <div>
                <strong>Last operation failed</strong>
                <p>{recommendation.error}</p>
              </div>
            </div>
          )}

          <section className="metric-grid">
            <div className="metric-card">
              <span>Observed latency</span>
              <strong>{formatLatency(recommendation.latency_ms)}</strong>
            </div>
            <div className="metric-card">
              <span>Plan cost</span>
              <strong>{formatCost(recommendation.total_cost)}</strong>
            </div>
            <div className="metric-card">
              <span>Seq scans</span>
              <strong>{summary.seq_scan_count ?? 0}</strong>
            </div>
            <div className="metric-card">
              <span>Sort nodes</span>
              <strong>{summary.sort_count ?? 0}</strong>
            </div>
          </section>

          <section className="detail-section">
            <div className="section-heading">
              <h3>Query</h3>
              <button type="button" className="text-button" onClick={() => copy(recommendation.sql, "SQL")}>
                <Copy size={14} /> Copy SQL
              </button>
            </div>
            <pre className="code-block sql-block">{recommendation.sql}</pre>
          </section>

          {canApply && (
            <section className="detail-section">
              <div className="section-heading">
                <h3>Recommended indexes</h3>
                <span className="section-note">Validated before execution</span>
              </div>
              {recommendation.recommended_indexes.map((statement) => (
                <div className="index-card" key={statement}>
                  <Database size={18} />
                  <code>{statement}</code>
                  <button
                    type="button"
                    className="icon-button"
                    aria-label="Copy index statement"
                    onClick={() => copy(`${statement};`, "Index statement")}
                  >
                    <Copy size={15} />
                  </button>
                </div>
              ))}
            </section>
          )}

          {recommendation.rewritten_sql && recommendation.rewritten_sql !== recommendation.sql && (
            <section className="detail-section">
              <div className="section-heading">
                <h3>Suggested rewrite</h3>
                <button
                  type="button"
                  className="text-button"
                  onClick={() => copy(recommendation.rewritten_sql, "Rewritten SQL")}
                >
                  <Copy size={14} /> Copy
                </button>
              </div>
              <pre className="code-block sql-block">{recommendation.rewritten_sql}</pre>
            </section>
          )}

          <section className="detail-section">
            <div className="section-heading">
              <h3>Execution plan</h3>
              <span className="section-note">
                {recommendation.plan_nodes.length} nodes · {summary.root_node_type ?? "Unknown"}
              </span>
            </div>
            <div className="plan-list">
              {recommendation.plan_nodes.map((node, index) => (
                <div
                  className="plan-node"
                  key={`${node.node_type}-${index}`}
                  style={{ marginLeft: `${Math.min(node.depth, 6) * 18}px` }}
                >
                  <div className="plan-node-line" />
                  <div className="plan-node-content">
                    <div className="plan-node-header">
                      <strong>{node.node_type}</strong>
                      <span>{formatCost(node.total_cost)} cost · {node.plan_rows.toLocaleString()} rows</span>
                    </div>
                    {(node.relation_name || node.index_name || node.filter || node.sort_key) && (
                      <div className="plan-node-details">
                        {node.relation_name && <span>Relation: {node.relation_name}</span>}
                        {node.index_name && <span>Index: {node.index_name}</span>}
                        {node.filter && <span>Filter: {node.filter}</span>}
                        {node.sort_key && (
                          <span>
                            Sort: {Array.isArray(node.sort_key) ? node.sort_key.join(", ") : node.sort_key}
                          </span>
                        )}
                      </div>
                    )}
                  </div>
                </div>
              ))}
            </div>
          </section>

          <section className="detail-section metadata-grid">
            <div>
              <span>Discovered</span>
              <strong>{formatDate(recommendation.created_at)}</strong>
            </div>
            <div>
              <span>Applied</span>
              <strong>{formatDate(recommendation.applied_at)}</strong>
            </div>
            <div>
              <span>Fingerprint</span>
              <strong className="mono-small">{shortFingerprint(recommendation.fingerprint)}</strong>
            </div>
          </section>
        </div>

        <footer className="drawer-footer">
          <div className="apply-note">
            {recommendation.status === "applied" ? (
              <CheckCircle2 size={18} />
            ) : (
              <Clock3 size={18} />
            )}
            <span>
              {recommendation.status === "applied"
                ? "This recommendation has been applied"
                : "Review the SQL before applying it to PostgreSQL"}
            </span>
          </div>
          <button
            type="button"
            className="primary-button"
            disabled={!canApply}
            onClick={() => onApply(recommendation)}
          >
            <Check size={17} />
            {recommendation.status === "applied" ? "Re-apply indexes" : "Apply indexes"}
          </button>
        </footer>
      </aside>
    </div>,
    document.body,
  );
}