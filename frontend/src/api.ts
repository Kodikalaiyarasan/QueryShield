import type { ApplyResult, Health, Recommendation, Stats } from "./types";

const configuredBase = import.meta.env.VITE_API_BASE_URL as string | undefined;
const API_BASE = (configuredBase ?? "").replace(/\/$/, "");

async function request<T>(path: string, init?: RequestInit): Promise<T> {
  const response = await fetch(`${API_BASE}${path}`, init);
  if (!response.ok) {
    let message = `Request failed with HTTP ${response.status}`;
    try {
      const body = (await response.json()) as { detail?: unknown };
      if (typeof body.detail === "string") {
        message = body.detail;
      } else if (Array.isArray(body.detail)) {
        message = body.detail
          .map((item) => (typeof item === "object" && item && "msg" in item ? String(item.msg) : String(item)))
          .join(", ");
      }
    } catch {
      // Keep the HTTP status message when the response is not JSON.
    }
    throw new Error(message);
  }
  return (await response.json()) as T;
}

export function getHealth(): Promise<Health> {
  return request<Health>("/health");
}

export function getStats(): Promise<Stats> {
  return request<Stats>("/api/v1/stats");
}

export function getRecommendations(limit = 200): Promise<Recommendation[]> {
  return request<Recommendation[]>(`/api/v1/recommendations?limit=${limit}`);
}

export function applyRecommendation(fingerprint: string): Promise<ApplyResult> {
  return request<ApplyResult>(`/api/v1/recommendations/${fingerprint}/apply`, {
    method: "POST",
    headers: {
      "X-Confirm-Apply": "true",
    },
  });
}

export async function copyText(value: string): Promise<void> {
  if (navigator.clipboard?.writeText) {
    await navigator.clipboard.writeText(value);
    return;
  }
  const textarea = document.createElement("textarea");
  textarea.value = value;
  textarea.style.position = "fixed";
  textarea.style.opacity = "0";
  document.body.appendChild(textarea);
  textarea.select();
  document.execCommand("copy");
  textarea.remove();
}