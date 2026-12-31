import { randomUUID } from "node:crypto";
import { AgentError, type Action, type Mode, type TaskContext } from "../contracts.ts";
import { describeRequest, sha256, type RequestScope } from "./scope.ts";

export type { RequestScope, ScopePath } from "./scope.ts";

export interface ApprovalRef {
  readonly sessionId: string;
  readonly taskId: string;
  readonly approvalId: string;
  readonly digest: string;
}

export interface ApprovalRequest extends ApprovalRef {
  readonly kind: "remote";
  readonly mode: Mode;
  readonly provider: string;
  readonly model: string;
  /** Display origin only. The digest binds the complete endpoint. */
  readonly endpoint: string;
  readonly scope: RequestScope;
  readonly expiresAt: number;
}

export interface ApprovalQueueOptions {
  mode: Mode;
  onRequired: (request: ApprovalRequest) => void;
  timeoutMs?: number;
}

/** Local policy assumes the host has already authorized a restricted workspace.
 * Applying an approved diff is a separate host operation, never a model tool. */
export function permissionFor(mode: Mode, kind: Action["kind"] | "apply"): "allow" | "approval" | "deny" {
  if (mode !== "ask" && mode !== "plan" && mode !== "agent") return "deny";
  switch (kind) {
    case "read": return "allow";
    case "propose": return mode === "ask" ? "deny" : "allow";
    case "remote": return "approval";
    case "apply": return mode === "agent" ? "approval" : "deny";
    default: return "deny";
  }
}

interface Pending {
  request: ApprovalRequest;
  signal: AbortSignal;
  finish(error?: AgentError): void;
}

type Remote = Extract<Action, { kind: "remote" }>;

function digest(ctx: TaskContext, id: string, mode: Mode, action: Remote, requestSha256: string): string {
  return sha256(JSON.stringify([
    "remote", ctx.sessionId, ctx.taskId, id, mode,
    action.provider, action.model, action.endpoint, requestSha256,
  ]));
}

function describe(ctx: TaskContext, mode: Mode, action: Remote, timeoutMs: number): ApprovalRequest {
  try {
    const { origin, protocol } = new URL(action.endpoint);
    const label = (value: string) => typeof value === "string" && value.length > 0 &&
      value.length <= 256 && !/[\u0000-\u001f\u007f]/.test(value);
    if ((protocol !== "https:" && protocol !== "http:") || !label(action.provider) || !label(action.model)) {
      throw new TypeError();
    }
    const scope = describeRequest(JSON.stringify(action.request));
    const approvalId = randomUUID();
    return Object.freeze({
      kind: "remote", sessionId: ctx.sessionId, taskId: ctx.taskId, approvalId,
      digest: digest(ctx, approvalId, mode, action, scope.requestSha256), mode,
      provider: action.provider, model: action.model, endpoint: origin, scope,
      expiresAt: Date.now() + timeoutMs,
    });
  } catch {
    throw new AgentError("PERMISSION_DENIED", "Cannot describe the outbound request safely.");
  }
}

const cancelled = () => new AgentError("CANCELLED", "Task cancelled.");
const closed = () => new AgentError("APPROVAL_CLOSED", "Approval queue closed.");
const expired = () => new AgentError("APPROVAL_TIMEOUT", "Approval expired.");

/** One queue per session. Pass only authorize to the runtime, never resolve. */
export class ApprovalQueue {
  readonly #mode: Mode;
  readonly #timeoutMs: number;
  readonly #onRequired: ApprovalQueueOptions["onRequired"];
  readonly #pending = new Map<string, Pending>();
  #closed = false;

  constructor(options: ApprovalQueueOptions) {
    this.#mode = options.mode;
    this.#onRequired = options.onRequired;
    this.#timeoutMs = options.timeoutMs ?? 120_000;
    if (!Number.isSafeInteger(this.#timeoutMs) || this.#timeoutMs < 1 || this.#timeoutMs > 2_147_483_647) {
      throw new AgentError("INVALID_ARGUMENT", "Invalid approval timeout.");
    }
  }

  get pendingCount(): number { return this.#pending.size; }

  readonly authorize = async (ctx: TaskContext, action: Action): Promise<void> => {
    const { signal } = ctx;
    if (this.#closed) throw closed();
    if (signal.aborted) throw cancelled();
    const permission = permissionFor(this.#mode, action?.kind);
    if (permission === "allow") return;
    if (permission !== "approval" || action.kind !== "remote" ||
        typeof ctx.sessionId !== "string" || !ctx.sessionId || typeof ctx.taskId !== "string" || !ctx.taskId) {
      throw new AgentError("PERMISSION_DENIED", "Action is not available in this session.");
    }
    const request = describe(ctx, this.#mode, action, this.#timeoutMs);
    if (this.#closed) throw closed();
    await this.#wait(request, signal);
    if (this.#closed) throw closed();
    if (signal.aborted) throw cancelled();

    // The kernel sends the same immutable snapshot. Fail closed if an adapter
    // replaced any part of it or the target while the host was reviewing it.
    try {
      if (action.kind === "remote" && ctx.signal === signal &&
          digest(ctx, request.approvalId, this.#mode, action, sha256(JSON.stringify(action.request))) === request.digest) {
        return;
      }
    } catch { /* An unserializable replacement also invalidates approval. */ }
    throw new AgentError("APPROVAL_STALE", "The approved request changed.");
  };

  /** Host-only. A mismatched, expired or already consumed decision is inert. */
  resolve(ref: ApprovalRef, approved: boolean): boolean {
    if (!ref || typeof approved !== "boolean") return false;
    const entry = this.#pending.get(ref.approvalId);
    if (!entry || entry.request.sessionId !== ref.sessionId || entry.request.taskId !== ref.taskId ||
        entry.request.digest !== ref.digest) return false;
    if (entry.signal.aborted || Date.now() >= entry.request.expiresAt) {
      entry.finish(entry.signal.aborted ? cancelled() : expired());
      return false;
    }
    entry.finish(approved ? undefined : new AgentError("APPROVAL_REJECTED", "Remote request rejected."));
    return true;
  }

  cancelTask(sessionId: string, taskId: string): void {
    for (const entry of this.#pending.values()) {
      if (entry.request.sessionId === sessionId && entry.request.taskId === taskId) entry.finish(cancelled());
    }
  }

  dispose(): void {
    this.#closed = true;
    for (const entry of this.#pending.values()) entry.finish(closed());
  }

  #wait(request: ApprovalRequest, signal: AbortSignal): Promise<void> {
    return new Promise((resolve, reject) => {
      const abort = () => finish(cancelled());
      const unavailable = () => finish(new AgentError("APPROVAL_UNAVAILABLE", "Could not request approval."));
      const timer = setTimeout(() => finish(expired()), this.#timeoutMs);
      const finish = (error?: AgentError) => {
        if (!this.#pending.delete(request.approvalId)) return;
        clearTimeout(timer);
        signal.removeEventListener("abort", abort);
        if (error) reject(error);
        else resolve();
      };
      // Registration precedes notification so even a synchronous UI decision
      // is associated with exactly one live request.
      this.#pending.set(request.approvalId, { request, signal, finish });
      signal.addEventListener("abort", abort, { once: true });
      if (signal.aborted) return abort();
      try { void Promise.resolve(this.#onRequired(request)).catch(unavailable); }
      catch { unavailable(); }
    });
  }
}
