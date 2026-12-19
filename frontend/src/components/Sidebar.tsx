import { Activity, LayoutDashboard, Shield, ShieldCheck, Sparkles } from "lucide-react";
import type { Health } from "../types";

export type View = "overview" | "recommendations" | "guardrails";

interface SidebarProps {
  activeView: View;
  onNavigate: (view: View) => void;
  health: Health | null;
}

const navigation = [
  { id: "overview" as const, label: "Overview", icon: LayoutDashboard },
  { id: "recommendations" as const, label: "Recommendations", icon: Sparkles },
  { id: "guardrails" as const, label: "Guardrails", icon: Shield },
];

export default function Sidebar({ activeView, onNavigate, health }: SidebarProps) {
  const healthy = health?.status === "ok";
  return (
    <aside className="sidebar">
      <div className="brand">
        <div className="brand-mark">
          <ShieldCheck size={25} strokeWidth={2.2} />
        </div>
        <div>
          <div className="brand-name">QueryShield</div>
          <div className="brand-subtitle">Database Control Plane</div>
        </div>
      </div>

      <nav className="navigation" aria-label="Main navigation">
        <div className="nav-label">WORKSPACE</div>
        {navigation.map((item) => {
          const Icon = item.icon;
          return (
            <button
              key={item.id}
              className={`nav-item ${activeView === item.id ? "active" : ""}`}
              onClick={() => onNavigate(item.id)}
              type="button"
            >
              <Icon size={18} />
              <span>{item.label}</span>
            </button>
          );
        })}
      </nav>

      <div className="sidebar-footer">
        <div className="system-card">
          <div className="system-card-header">
            <Activity size={16} />
            <span>System status</span>
          </div>
          <div className={`system-state ${healthy ? "healthy" : "degraded"}`}>
            <span className="status-dot" />
            {healthy ? "All systems operational" : "Degraded"}
          </div>
          <div className="system-meta">
            <span>Mode</span>
            <strong>{health?.bedrock_mode === "aws" ? "Amazon Bedrock" : "Local rules"}</strong>
          </div>
          <div className="system-meta">
            <span>Processed</span>
            <strong>{health?.processed_queries ?? 0} queries</strong>
          </div>
        </div>
        <div className="sidebar-version">QueryShield v1.0 · PostgreSQL 16</div>
      </div>
    </aside>
  );
}