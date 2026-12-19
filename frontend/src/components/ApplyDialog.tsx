import { useEffect, useState } from "react";
import { createPortal } from "react-dom";
import { AlertTriangle, Check, LoaderCircle, X } from "lucide-react";
import type { Recommendation } from "../types";

interface ApplyDialogProps {
  recommendation: Recommendation;
  applying: boolean;
  onClose: () => void;
  onConfirm: () => void;
}

export default function ApplyDialog({
  recommendation,
  applying,
  onClose,
  onConfirm,
}: ApplyDialogProps) {
  const [confirmed, setConfirmed] = useState(false);

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape" && !applying) onClose();
    };
    document.addEventListener("keydown", onKeyDown);
    return () => document.removeEventListener("keydown", onKeyDown);
  }, [applying, onClose]);

  return createPortal(
    <div className="modal-backdrop" onMouseDown={() => !applying && onClose()}>
      <section className="confirm-dialog" onMouseDown={(event) => event.stopPropagation()}>
        <header className="confirm-header">
          <div className="confirm-icon">
            <AlertTriangle size={23} />
          </div>
          <button
            type="button"
            className="icon-button"
            aria-label="Close"
            disabled={applying}
            onClick={onClose}
          >
            <X size={18} />
          </button>
        </header>
        <div className="confirm-body">
          <div className="drawer-eyebrow">CONFIRM DATABASE CHANGE</div>
          <h2>Apply recommended indexes?</h2>
          <p>
            QueryShield will execute the following statement
            {recommendation.recommended_indexes.length === 1 ? "" : "s"} on PostgreSQL using
            autocommit and CREATE INDEX CONCURRENTLY.
          </p>
          <div className="confirm-statements">
            {recommendation.recommended_indexes.map((statement) => (
              <code key={statement}>{statement};</code>
            ))}
          </div>
          <label className="confirm-check">
            <input
              type="checkbox"
              checked={confirmed}
              onChange={(event) => setConfirmed(event.target.checked)}
            />
            <span>I reviewed the SQL and authorize this database change.</span>
          </label>
        </div>
        <footer className="confirm-footer">
          <button type="button" className="secondary-button" disabled={applying} onClick={onClose}>
            Cancel
          </button>
          <button
            type="button"
            className="primary-button"
            disabled={!confirmed || applying}
            onClick={onConfirm}
          >
            {applying ? <LoaderCircle className="spin" size={17} /> : <Check size={17} />}
            {applying ? "Applying…" : "Apply indexes"}
          </button>
        </footer>
      </section>
    </div>,
    document.body,
  );
}