import { ArrowUpRight, Database, Inbox } from "lucide-react";
import type { Recommendation } from "../types";
import { formatDate, formatLatency, shortFingerprint, sqlPreview, statusLabel } from "../format";

interface RecommendationTableProps {
  recommendations: Recommendation[];
  onSelect: (recommendation: Recommendation) => void;
  compact?: boolean;
}

export default function RecommendationTable({
  recommendations,
  onSelect,
  compact = false,
}: RecommendationTableProps) {
  if (recommendations.length === 0) {
    return (
      <div className="empty-state">
        <div className="empty-icon">
          <Inbox size={25} />
        </div>
        <h3>No recommendations yet</h3>
        <p>
          Run a query through port 5433 that exceeds the slow-query threshold. The optimizer will
          analyze its real EXPLAIN plan and place the result here.
        </p>
      </div>
    );
  }

  return (
    <div className="table-wrap">
      <table className="recommendation-table">
        <thead>
          <tr>
            <th>Query</th>
            <th>Impact</th>
            <th>Status</th>
            <th>Latency</th>
            {!compact && <th>Total cost</th>}
            <th>Discovered</th>
            <th aria-label="Open recommendation" />
          </tr>
        </thead>
        <tbody>
          {recommendations.map((recommendation) => (
            <tr key={recommendation.fingerprint} onClick={() => onSelect(recommendation)}>
              <td>
                <div className="query-cell">
                  <span className="query-icon">
                    <Database size={16} />
                  </span>
                  <div>
                    <div className="query-preview">{sqlPreview(recommendation.sql)}</div>
                    <div className="fingerprint">{shortFingerprint(recommendation.fingerprint)}</div>
                  </div>
                </div>
              </td>
              <td>
                <span className={`badge impact-${recommendation.estimated_impact.toLowerCase()}`}>
                  {recommendation.estimated_impact}
                </span>
              </td>
              <td>
                <span className={`status-badge status-${recommendation.status}`}>
                  <span className="status-dot" />
                  {statusLabel(recommendation.status)}
                </span>
              </td>
              <td className="mono-cell">{formatLatency(recommendation.latency_ms)}</td>
              {!compact && <td className="mono-cell">{Math.round(recommendation.total_cost).toLocaleString()}</td>}
              <td className="muted-cell">{formatDate(recommendation.created_at)}</td>
              <td>
                <button
                  type="button"
                  className="icon-button"
                  aria-label="Open recommendation"
                  onClick={(event) => {
                    event.stopPropagation();
                    onSelect(recommendation);
                  }}
                >
                  <ArrowUpRight size={17} />
                </button>
              </td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}