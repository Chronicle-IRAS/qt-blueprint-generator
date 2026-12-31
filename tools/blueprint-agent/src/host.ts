import { blueprintTools } from "./blueprint/index.ts";
import {
  AgentError, type Limits, type Mode, type ModelClient, type RuntimeEvent,
} from "./contracts.ts";
import { createPatchTools, ProposalStore } from "./patches/index.ts";
import { ApprovalQueue, permissionFor, type ApprovalRef } from "./permissions/index.ts";
import { projectTools } from "./project/index.ts";
import { inspectProject, projectState } from "./project/state.ts";
import type { ProtocolHost } from "./protocol/index.ts";
import { BlueprintRuntime } from "./runtime.ts";
import { SessionStore, type SessionSnapshot } from "./session/index.ts";
import { Workspace, checkText } from "./workspace/index.ts";

export interface HostOptions {
  workspace: string;
  sessions?: string;
  client?: ModelClient;
  mode?: Mode;
  limits?: Partial<Limits>;
}

interface Session {
  snapshot: SessionSnapshot;
  proposals: ProposalStore;
  busy: boolean;
  approvals?: ApprovalQueue;
  runtime?: BlueprintRuntime;
  shown: Set<string>;
}

type Prompt = Parameters<ProtocolHost["prompt"]>[0];
type Apply = Parameters<ProtocolHost["apply"]>[0];

function busy(): never {
  throw new AgentError("BUSY", "Finish the current session operation first.");
}

function receivedPreview(event: RuntimeEvent): string | undefined {
  if (event.type !== "tool.completed" || event.isError !== false ||
      !["propose_patch", "propose_blueprint_edit", "preview_diff"].includes(String(event.name))) return;
  const data = event.result;
  if (data && typeof data === "object" && "proposalId" in data && typeof data.proposalId === "string" &&
      "diff" in data && typeof data.diff === "string" && data.diff) return data.proposalId;
}

/** A single trusted startup configuration. RPC and tools cannot change it. */
export class BlueprintHost implements ProtocolHost {
  readonly #mode: Mode;
  readonly #client?: ModelClient;
  readonly #root: string;
  readonly #limits: Partial<Limits>;
  readonly #store: SessionStore;
  readonly #sessions = new Map<string, Session>();
  #workspace?: Promise<Workspace>;
  readonly #shutdown = new AbortController();
  #opening = 0;
  #disposed = false;

  constructor(options: HostOptions) {
    this.#mode = options.mode ?? "plan";
    if (permissionFor(this.#mode, "read") !== "allow") throw new AgentError("INVALID_CONFIG", "Invalid mode.");
    this.#root = options.workspace;
    this.#client = options.client;
    this.#limits = { ...options.limits };
    this.#store = new SessionStore(options.sessions);
  }

  #check() {
    if (this.#disposed) throw new AgentError("DISPOSED", "Host closed.");
  }

  #authorizedRoot() {
    this.#check();
    return this.#workspace ??= Workspace.open(this.#root);
  }

  async inspect(): Promise<unknown> {
    return inspectProject(await this.#authorizedRoot(), new AbortController().signal);
  }

  create() { return this.#open(); }
  resume(sessionId: string) { return this.#open(sessionId); }

  async #open(id?: string) {
    this.#check();
    if (this.#sessions.size + this.#opening >= 16 || (id !== undefined && this.#sessions.has(id))) busy();
    this.#opening++;
    try {
      const workspace = await this.#authorizedRoot();
      const binding = {
        workspace, provider: this.#client?.provider ?? "offline",
        model: this.#client?.model ?? "", endpoint: this.#client?.endpoint ?? "",
      };
      const snapshot = id === undefined
        ? await this.#store.create(binding)
        : await this.#store.resume(id, binding);
      this.#check();
      if (this.#sessions.has(snapshot.id)) busy();
      this.#sessions.set(snapshot.id, {
        snapshot, proposals: new ProposalStore(workspace), shown: new Set(), busy: false,
      });
      return {
        sessionId: snapshot.id, workspaceChanged: snapshot.workspaceChanged,
        history: structuredClone(snapshot.history),
      };
    } finally {
      this.#opening--;
    }
  }

  #session(id: string) {
    this.#check();
    const session = this.#sessions.get(id);
    if (!session) throw new AgentError("SESSION_NOT_FOUND", "No open session.");
    if (session.busy) busy();
    return session;
  }

  async close(sessionId: string) {
    const session = this.#session(sessionId);
    session.proposals.dispose();
    this.#sessions.delete(sessionId);
  }

  decide(ref: ApprovalRef & { approved: boolean }): boolean {
    return this.#sessions.get(ref.sessionId)?.approvals?.resolve(ref, ref.approved) ?? false;
  }

  async prompt(input: Prompt) {
    const session = this.#session(input.sessionId);
    const signal = AbortSignal.any([input.signal, this.#shutdown.signal]);
    const checkActive = () => {
      if (signal.aborted) throw new AgentError("CANCELLED", "Task cancelled.");
    };
    session.busy = true;
    try {
      if (!this.#client) throw new AgentError("MODEL_REQUIRED", "Select a model and endpoint at startup.");
      // Preflight failures must also invalidate this session's previous previews.
      checkText(input.prompt);
      const workspace = await this.#authorizedRoot();
      checkActive();
      const proposals = session.proposals;
      const tools = [
        ...projectTools(workspace), ...blueprintTools(workspace, proposals), ...createPatchTools(proposals),
      ].filter(tool => permissionFor(this.#mode, tool.access) === "allow");
      const approvals = new ApprovalQueue({
        mode: this.#mode,
        onRequired: request => input.emit?.({ type: "approval.required", ...request }),
      });
      session.approvals = approvals;
      let state: string | undefined;
      const checkState = (current: string) => {
        if (state !== undefined && state !== current)
          throw new AgentError("STALE_PROJECT", "Workspace changed during the task. Inspect it again.");
        state = current;
      };
      const runtime = new BlueprintRuntime({
        client: this.#client,
        tools,
        limits: this.#limits,
        context: async ctx => {
          const index = await inspectProject(workspace, ctx.signal, true);
          checkState(index.projectState);
          return JSON.stringify({ ...index, changedSinceCheckpoint: session.snapshot.projectState !== index.projectState });
        },
        authorize: async (ctx, action) => {
          if (action.kind === "remote") await this.#store.assertCurrent(session.snapshot, ctx.signal);
          await approvals.authorize(ctx, action);
          // The human may leave a prompt open while editing in another application.
          if (action.kind === "remote") {
            checkState(await projectState(workspace, ctx.signal));
            await this.#store.assertCurrent(session.snapshot, ctx.signal);
          }
        },
      });
      session.runtime = runtime;
      const shown = new Set<string>();
      const result = await runtime.prompt({
        ...input, signal,
        history: session.snapshot.history,
        emit: event => {
          // The protocol owns lifecycle messages and publishes completion only after saving.
          if (event.type.startsWith("agent.")) return;
          input.emit?.(event);
          const id = receivedPreview(event);
          if (id) shown.add(id);
        },
      });
      checkActive();
      session.snapshot = await this.#store.save(session.snapshot,
        [...session.snapshot.history, { user: input.prompt, assistant: result.text }],
        { expectedProjectState: state, signal });
      // A successful atomic save is final even if cancellation raced with the rename.
      session.shown = shown;
      return { ...result, committed: true as const };
    } catch (error) {
      session.shown.clear();
      session.proposals.dispose();
      if (!this.#disposed && this.#workspace) {
        const workspace = await this.#workspace;
        session.proposals = new ProposalStore(workspace);
      }
      throw error;
    } finally {
      session.approvals?.dispose();
      session.runtime?.dispose();
      delete session.approvals;
      delete session.runtime;
      session.busy = false;
    }
  }

  async apply(input: Apply) {
    const session = this.#session(input.sessionId);
    if (permissionFor(this.#mode, "apply") !== "approval" || input.approved !== true ||
        !session.shown.has(input.proposalId)) {
      throw new AgentError("PERMISSION_DENIED", "An approved preview from this session is required.");
    }
    session.busy = true;
    try {
      await this.#store.assertCurrent(session.snapshot, input.signal);
      return await session.proposals.apply(input.proposalId, input, input.signal);
    } finally {
      session.shown.delete(input.proposalId);
      session.busy = false;
    }
  }

  async dispose() {
    this.#disposed = true;
    this.#shutdown.abort();
    for (const session of this.#sessions.values()) {
      session.runtime?.dispose();
      session.approvals?.dispose();
      session.proposals.dispose();
    }
    this.#sessions.clear();
  }
}
