import { randomUUID } from "node:crypto";
import type { Readable, Writable } from "node:stream";
import { AgentError, type RunResult, type RuntimeEvent, type TaskContext, type Turn } from "../contracts.ts";
import { fields, frames, invalidParams, maxInputBytes, maxOutputBytes, Output, parse, publicFault, RpcFault,
  type Id, type Request } from "./wire.ts";

interface SessionInfo { sessionId: string; workspaceChanged: boolean; history: Turn[] }
interface TaskRef { sessionId: string; taskId: string }

/** The embedding process owns workspace, credentials, model and policy. */
export interface ProtocolHost {
  create(): Promise<SessionInfo>;
  resume(sessionId: string): Promise<SessionInfo>;
  close(sessionId: string): Promise<void>;
  /** Only a host that has published the turn may report committed. This flag stays off the wire. */
  prompt(input: TaskContext & { prompt: string; emit: (event: RuntimeEvent) => void }):
    Promise<RunResult & { committed?: true }>;
  decide(input: TaskRef & { approvalId: string; digest: string; approved: boolean }): boolean;
  apply(input: { sessionId: string; proposalId: string; baseSha256: string; targetSha256: string;
    approved: true; signal: AbortSignal }): Promise<{ path: string; sha256: string }>;
  dispose(): Promise<void>;
}

export const protocolVersion = 1;
const maxSessions = 16;
const maxPromptChars = 32_768;
const methods = {
  initialize: ["protocolVersion"],
  "session.create": [],
  "session.resume": ["sessionId"],
  "session.close": ["sessionId"],
  "agent.prompt": ["sessionId", "prompt"],
  "agent.cancel": ["sessionId", "taskId"],
  "tool.approve": ["sessionId", "taskId", "approvalId", "digest"],
  "tool.reject": ["sessionId", "taskId", "approvalId", "digest"],
  "proposal.apply": ["sessionId", "proposalId", "baseSha256", "targetSha256", "approved"],
  shutdown: [],
} as const;

// Only send the public event fields. Raw model messages and reasoning remain
// private to the host. Lifecycle and routing identifiers belong to the server.
const eventFields = {
  "message.delta": ["text"],
  "tool.started": ["callId", "name"],
  "tool.completed": ["callId", "name", "isError", "result"],
  "usage.updated": ["usage", "requests", "steps", "model", "actualModel", "estimated"],
  "approval.required": ["approvalId", "digest", "mode", "kind", "scope", "expiresAt", "provider", "model", "endpoint"],
} as const;
const events = ["agent.started", ...Object.keys(eventFields), "agent.completed", "agent.cancelled", "agent.failed"];
const uuid = (v: unknown): v is string => typeof v === "string" &&
  /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(v);
const digest = (v: unknown): v is string => typeof v === "string" && /^[0-9a-f]{64}$/.test(v);
const busy = () => new RpcFault(-32004, "BUSY", "Another operation is still active.");

interface Task {
  taskId: string;
  controller: AbortController;
  approvals: Map<string, string>;
  done: Promise<void>;
}
interface Session { task?: Task; closing?: boolean }

/**
 * One UTF-8 JSON-RPC 2.0 object per line. The input loop never waits on a
 * task: approvals and cancellation must work while the model is blocked.
 * Resolves after EOF or shutdown, pending calls, host disposal and output.
 */
export async function serveStdio(host: ProtocolHost, input: Readable = process.stdin,
  output: Writable = process.stdout): Promise<void> {
  const wire = new Output(input, output);
  const pending = new Map<Id, Promise<void>>();
  const sessions = new Map<string, Session>();
  const resuming = new Set<string>();
  let opening = 0;
  let initialized = false;
  let shutdownId: Id | undefined;
  let writing: { sessionId: string; controller: AbortController } | undefined;

  async function run(session: Session, task: Task, sessionId: string, prompt: string) {
    const { controller, taskId, approvals } = task;
    const { signal } = controller;
    const notify = (method: string, data: object = {}) => {
      wire.send({ jsonrpc: "2.0", method, params: { ...data, sessionId, taskId } });
      if (wire.failed) controller.abort();
    };
    let eventError: RpcFault | undefined;
    function emit(event: RuntimeEvent) {
      if (session.task !== task || signal.aborted || !Object.hasOwn(eventFields, event.type)) return;
      try {
        if ((event.sessionId !== undefined && event.sessionId !== sessionId) ||
            (event.taskId !== undefined && event.taskId !== taskId)) throw new Error();
        if (event.type === "approval.required") {
          if (!uuid(event.approvalId) || !digest(event.digest) || approvals.has(event.approvalId) ||
              approvals.size >= 64) throw new Error();
          approvals.set(event.approvalId, event.digest);
        }
        const keys = eventFields[event.type as keyof typeof eventFields];
        notify(event.type, Object.fromEntries(keys.map(key => [key, event[key]])));
      } catch (error) {
        eventError = publicFault(error);
        controller.abort();
      }
    }
    try {
      notify("agent.started");
      signal.throwIfAborted();
      const { text, usage, requests, steps, actualModel, committed } =
        await host.prompt({ sessionId, taskId, prompt, signal, emit });
      if (signal.aborted && committed !== true) throw new AgentError("CANCELLED", "Task cancelled.");
      notify("agent.completed", { text, usage, requests, steps, actualModel });
    } catch (error) {
      const cancelled = signal.aborted || (error instanceof AgentError && error.code === "CANCELLED");
      const { code, message } = eventError ?? publicFault(cancelled ? new AgentError("CANCELLED", "") : error);
      notify(code === "CANCELLED" ? "agent.cancelled" : "agent.failed", { error: { code, message } });
    } finally {
      delete session.task;
    }
  }

  async function dispatch({ id, method, params }: Request) {
    const reply = (result: unknown) => wire.send({ jsonrpc: "2.0", id, result });
    if (!Object.hasOwn(methods, method)) throw new RpcFault(-32601, "METHOD_NOT_FOUND", "Method not found.");
    fields(params, ...methods[method as keyof typeof methods]);
    if (method === "initialize") {
      if (initialized) throw new RpcFault(-32002, "ALREADY_INITIALIZED", "Already initialized.");
      if (params.protocolVersion !== protocolVersion)
        throw new RpcFault(-32001, "UNSUPPORTED_VERSION", "Expected protocolVersion 1.");
      initialized = true;
      return reply({ protocolVersion, methods: Object.keys(methods), events,
        limits: { maxInputBytes, maxOutputBytes, maxPromptChars, maxSessions } });
    }
    if (!initialized) throw new RpcFault(-32000, "NOT_INITIALIZED", "Initialize the connection first.");
    if (method === "shutdown") {
      shutdownId = id;
      return;
    }

    if (method === "session.create" || method === "session.resume") {
      const requested = params.sessionId;
      if (method === "session.resume" && !uuid(requested)) return invalidParams();
      if (typeof requested === "string" && (sessions.has(requested) || resuming.has(requested))) throw busy();
      if (sessions.size + opening >= maxSessions) throw new RpcFault(-32008, "SESSION_LIMIT", "Too many open sessions.");
      opening++;
      if (typeof requested === "string") resuming.add(requested);
      try {
        const info = typeof requested === "string" ? await host.resume(requested) : await host.create();
        if (!uuid(info.sessionId) || sessions.has(info.sessionId) ||
            (requested !== undefined && info.sessionId !== requested)) throw new Error();
        try {
          const history = info.history.map(({ user, assistant }) => ({ user, assistant }));
          reply({ sessionId: info.sessionId, workspaceChanged: info.workspaceChanged, history });
          sessions.set(info.sessionId, {});
        } catch (error) {
          await host.close(info.sessionId);
          throw error;
        }
      } finally {
        opening--;
        if (typeof requested === "string") resuming.delete(requested);
      }
      return;
    }

    const { sessionId, taskId } = params;
    if (!uuid(sessionId)) return invalidParams();
    const session = sessions.get(sessionId);
    if (!session) throw new RpcFault(-32003, "SESSION_NOT_OPEN", "Open or resume the session first.");
    if (session.closing) throw busy();

    if (method === "session.close") {
      if (writing?.sessionId === sessionId) throw busy();
      session.closing = true;
      try {
        const { task } = session;
        if (task) {
          task.controller.abort();
          await task.done;
        }
        await host.close(sessionId);
        sessions.delete(sessionId);
        return reply(null);
      } finally {
        session.closing = false;
      }
    }
    if (method === "agent.prompt") {
      const { prompt } = params;
      if (typeof prompt !== "string" || !prompt.trim() || prompt.length > maxPromptChars ||
          /[\uD800-\uDFFF]/u.test(prompt)) return invalidParams();
      if (session.task || writing) throw busy();
      const task: Task = { taskId: randomUUID(), controller: new AbortController(), approvals: new Map(), done: Promise.resolve() };
      session.task = task;
      reply({ sessionId, taskId: task.taskId });
      task.done = run(session, task, sessionId, prompt);
      return;
    }
    if (method === "proposal.apply") {
      const { proposalId, baseSha256, targetSha256, approved } = params;
      if (!uuid(proposalId) || !digest(baseSha256) || !digest(targetSha256) || approved !== true) return invalidParams();
      // Every session shares the same workspace. Do not mutate it underneath
      // another model's context or permit two concurrent commits.
      if (writing || [...sessions.values()].some(s => s.task)) throw busy();
      const controller = new AbortController();
      writing = { sessionId, controller };
      try {
        const { path, sha256 } = await host.apply({ sessionId, proposalId, baseSha256, targetSha256,
          approved, signal: controller.signal });
        return reply({ path, sha256 });
      } finally {
        writing = undefined;
      }
    }

    if (!uuid(taskId)) return invalidParams();
    const task = session.task;
    if (!task || task.taskId !== taskId || task.controller.signal.aborted)
      throw new RpcFault(-32005, "TASK_NOT_ACTIVE", "Task is not active in this session.");
    if (method === "agent.cancel") {
      reply({ sessionId, taskId, cancelRequested: true });
      task.controller.abort();
      return;
    }
    if (method !== "tool.approve" && method !== "tool.reject") return invalidParams();
    const { approvalId, digest: hash } = params;
    if (!uuid(approvalId) || !digest(hash)) return invalidParams();
    const approved = method === "tool.approve";
    if (task.approvals.get(approvalId) !== hash ||
        !host.decide({ sessionId, taskId, approvalId, digest: hash, approved })) {
      throw new RpcFault(-32006, "APPROVAL_STALE", "No matching pending approval.");
    }
    task.approvals.delete(approvalId);
    reply({ sessionId, taskId, approvalId, approved });
  }

  let interrupted = false;
  try {
    for await (const frame of frames(input)) {
      if (wire.failed) break;
      let request: Request | undefined;
      try {
        request = parse(frame);
        if (!request) continue;
        const { id } = request;
        if (pending.has(id)) throw new RpcFault(-32600, "DUPLICATE_ID", "Request ID already pending.");
        const job = dispatch(request).catch(error => wire.error(id, error)).finally(() => pending.delete(id));
        pending.set(id, job);
      } catch (error) {
        wire.error(request?.id ?? null, error);
      }
      if (shutdownId !== undefined || wire.failed) break;
    }
  } catch {
    interrupted = true;
  }

  const tasks = [...sessions.values()].flatMap(session => session.task ?? []);
  for (const task of tasks) task.controller.abort();
  writing?.controller.abort();
  await Promise.allSettled([...pending.values(), ...tasks.map(task => task.done)]);
  try {
    await host.dispose();
    if (shutdownId !== undefined) wire.send({ jsonrpc: "2.0", id: shutdownId, result: null });
  } catch (error) {
    if (shutdownId !== undefined) wire.error(shutdownId, error);
    else interrupted = true;
  }
  await wire.finish();
  if (interrupted || wire.failed) throw new Error("Agent stdio connection failed.");
}
