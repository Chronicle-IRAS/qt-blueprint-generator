import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { createInterface } from "node:readline";
import { PassThrough, Readable, Writable } from "node:stream";
import test from "node:test";
import { AgentError, type RunResult, type RuntimeEvent } from "../src/contracts.ts";
import { ApprovalQueue } from "../src/permissions/index.ts";
import { protocolVersion, serveStdio, type ProtocolHost } from "../src/protocol/index.ts";
import { maxInputBytes, maxOutputBytes } from "../src/protocol/wire.ts";

const sessionId = randomUUID();
const usage = { inputTokens: 2, outputTokens: 3, cacheReadTokens: 0, cacheWriteTokens: 0 };
const result: RunResult = { text: "回答", usage, requests: 1, steps: 0, actualModel: "local-test" };
const proposal = { sessionId, proposalId: randomUUID(), baseSha256: "a".repeat(64),
  targetSha256: "b".repeat(64), approved: true };
const session = { sessionId, workspaceChanged: false, history: [] };
const version = { protocolVersion };
const input = { sessionId, prompt: "按钮计数器" };

function host(overrides: Partial<ProtocolHost> = {}): ProtocolHost {
  return {
    create: async () => session,
    resume: async id => ({ ...session, sessionId: id, workspaceChanged: true }),
    async close() {},
    prompt: async () => result,
    decide: () => false,
    apply: async () => { throw new AgentError("PERMISSION_DENIED", "not public"); },
    async dispose() {},
    ...overrides,
  };
}

interface Packet {
  jsonrpc: string;
  id?: number | string | null;
  method?: string;
  params?: Record<string, unknown>;
  result?: unknown;
  error?: { code: number; data: { code: string } };
}

const frame = (id: string | number | undefined, method: string, params?: unknown) =>
  JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n";

function connect(backend = host()) {
  const source = new PassThrough();
  const sink = new PassThrough();
  const lines = createInterface({ input: sink })[Symbol.asyncIterator]();
  const done = serveStdio(backend, source, sink).finally(() => sink.end());
  const next = async (): Promise<Packet> => {
    const packet = await lines.next();
    assert.equal(packet.done, false);
    const message = JSON.parse(packet.value) as Packet;
    assert.equal(message.jsonrpc, "2.0");
    return message;
  };
  const send = (id: string | number | undefined, method: string, params?: unknown) =>
    source.write(frame(id, method, params));
  const request = async (id: string | number, method: string, params?: unknown) => {
    send(id, method, params);
    const reply = await next();
    assert.equal(reply.id, id);
    return reply;
  };
  const event = async (name: string) => {
    const message = await next();
    assert.equal(message.id, undefined);
    assert.equal(message.method, name);
    assert.ok(message.params);
    return message.params;
  };
  const open = async () => {
    assert.equal((await request(0, "initialize", version)).error, undefined);
    assert.deepEqual((await request(1, "session.create")).result, session);
  };
  const start = async () => {
    const accepted = await request(2, "agent.prompt", input);
    const ids = await event("agent.started");
    assert.deepEqual(accepted.result, ids);
    assert.equal(ids.sessionId, sessionId);
    assert.equal(typeof ids.taskId, "string");
    return ids;
  };
  const end = async () => {
    source.end();
    await done;
    assert.equal((await lines.next()).done, true);
  };
  return { source, sink, done, next, send, request, event, open, start, end };
}

test("negotiate once, require explicit request IDs and keep host policy off the wire", async () => {
  let creates = 0, disposed = 0;
  const rpc = connect(host({ create: async () => { creates++; return session; }, async dispose() { disposed++; } }));
  rpc.send(undefined, "initialize", version);
  assert.equal((await rpc.request(0, "session.create")).error?.data.code, "NOT_INITIALIZED");
  assert.equal((await rpc.request(1, "initialize", { protocolVersion: 999 })).error?.data.code, "UNSUPPORTED_VERSION");
  const handshake = (await rpc.request("hi", "initialize", version)).result as Record<string, unknown>;
  assert.equal(handshake.protocolVersion, 1);
  assert.ok(Array.isArray(handshake.events) && handshake.events.includes("approval.required"));
  assert.equal((await rpc.request(2, "initialize", version)).error?.data.code, "ALREADY_INITIALIZED");
  rpc.send(undefined, "session.create");
  rpc.send(undefined, "shutdown");
  assert.equal((await rpc.request(3, "session.create", { workspace: "ignored" })).error?.code, -32602);
  assert.equal((await rpc.request(4, "session.create", null)).error?.code, -32602);
  assert.equal((await rpc.request(5, "constructor")).error?.code, -32601);
  assert.equal((await rpc.request(6, "session.resume", { sessionId: "../bad" })).error?.code, -32602);
  assert.equal(creates, 0);
  assert.equal((await rpc.request(7, "shutdown")).result, null);
  await rpc.done; // termination must not depend on the peer closing stdin
  assert.equal(disposed, 1);
});

test("UTF-8 byte boundaries, CRLF, malformed JSON, duplicate keys, oversized frames and EOF recovery", async () => {
  const rpc = connect();
  const init = Buffer.from(frame("中文", "initialize", version).replace("\n", "\r\n"));
  rpc.source.write(Buffer.from([0xff, 10]));
  rpc.source.write('{"broken"\n[]\n{"jsonrpc":"2.0","id":1,"method":"shutdown","m\\u0065thod":"initialize"}\n');
  rpc.source.write(Buffer.alloc(maxInputBytes, 65));
  rpc.source.write("overflow");
  rpc.source.write("discarded\n\r\n");
  for (const byte of init) rpc.source.write(Buffer.from([byte]));
  rpc.source.end(frame("last", "shutdown").trimEnd());
  for (const code of [-32700, -32700, -32600, -32600, -32600]) {
    const item = await rpc.next();
    assert.equal(item.id, null);
    assert.equal(item.error?.code, code);
  }
  assert.equal((await rpc.next()).id, "中文");
  assert.deepEqual(await rpc.next(), { jsonrpc: "2.0", id: "last", result: null });
  await rpc.done;
});

test("stream one ordered lifecycle, return only public fields and isolate resumed sessions", async () => {
  let late: ((event: RuntimeEvent) => void) | undefined;
  const rpc = connect(host({
    async prompt({ emit, prompt }) {
      assert.equal(prompt, "引号: \"🌱\" \n next");
      late = emit;
      emit({ type: "agent.started" });
      emit({ type: "message.delta", text: "回", reasoning: "private" });
      emit({ type: "tool.started", callId: "t1", name: "inspect_project" });
      emit({ type: "tool.completed", callId: "t1", name: "inspect_project", result: { nodes: 4 }, isError: false });
      emit({ type: "usage.updated", usage, requests: 1, steps: 0, model: "asked", actualModel: "returned", estimated: false });
      emit({ type: "agent.completed", text: "duplicate" });
      return { ...result, reasoning: "private" };
    },
    async resume(id) {
      return { sessionId: id, workspaceChanged: true, history: [{ user: "q", assistant: "a", reasoning: "private" }] };
    },
  }));
  await rpc.open();
  for (const prompt of [" ", "x".repeat(32769), "\ud800"]) {
    assert.equal((await rpc.request("bad", "agent.prompt", { sessionId, prompt })).error?.code, -32602);
  }
  const ref = (await rpc.request(2, "agent.prompt", { sessionId, prompt: "引号: \"🌱\" \n next" })).result as object;
  assert.deepEqual(await rpc.event("agent.started"), ref);
  assert.deepEqual(await rpc.event("message.delta"), { ...ref, text: "回" });
  assert.equal((await rpc.event("tool.started")).callId, "t1");
  assert.deepEqual((await rpc.event("tool.completed")).result, { nodes: 4 });
  assert.equal((await rpc.event("usage.updated")).actualModel, "returned");
  assert.deepEqual(await rpc.event("agent.completed"), { ...ref, ...result });
  late?.({ type: "message.delta", text: "late" });
  assert.equal((await rpc.request(3, "session.close", { sessionId })).result, null);
  assert.equal((await rpc.request(4, "agent.prompt", input)).error?.data.code, "SESSION_NOT_OPEN");
  const resumed = await rpc.request(5, "session.resume", { sessionId });
  assert.deepEqual(resumed.result, { sessionId, workspaceChanged: true, history: [{ user: "q", assistant: "a" }] });
  await rpc.end();
});

for (const approved of [false, true]) {
  test("bind an explicit, one-use " + (approved ? "approval" : "rejection") + " to the exact live request", async () => {
    let decisions = 0, sent = 0;
    let deliver: (event: RuntimeEvent) => void;
    const queue = new ApprovalQueue({ mode: "agent", onRequired: value => deliver({ type: "approval.required", ...value }) });
    const rpc = connect(host({
      async prompt(task) {
        deliver = task.emit;
        await queue.authorize(task, { kind: "remote", provider: "fixture", endpoint: "https://example.invalid/v1",
          model: "test", request: { messages: [{ role: "user", content: "private" }], tools: [], maxOutputTokens: 32 } });
        sent++; // local stand-in only
        return result;
      },
      decide(value) { decisions++; return queue.resolve(value, value.approved); },
      async dispose() { queue.dispose(); },
    }));
    await rpc.open();
    const ids = await rpc.start();
    const approval = await rpc.event("approval.required");
    assert.ok(!JSON.stringify(approval).includes("private"));
    const ref = { ...ids, approvalId: approval.approvalId, digest: approval.digest };
    rpc.send(undefined, "tool.approve", ref);
    assert.equal((await rpc.request(3, "tool.approve", { ...ref, digest: "0".repeat(64) })).error?.data.code, "APPROVAL_STALE");
    assert.equal((await rpc.request(4, "tool.approve", { ...ref, taskId: randomUUID() })).error?.data.code, "TASK_NOT_ACTIVE");
    assert.equal((await rpc.request(5, "tool.approve", { ...ref, sessionId: randomUUID() })).error?.data.code, "SESSION_NOT_OPEN");
    assert.equal(decisions, 0);
    assert.equal(sent, 0);
    const decision = await rpc.request(6, approved ? "tool.approve" : "tool.reject", ref);
    assert.deepEqual(decision.result, { ...ids, approvalId: ref.approvalId, approved });
    const event = await rpc.event(approved ? "agent.completed" : "agent.failed");
    if (!approved) assert.equal((event.error as { code: string }).code, "APPROVAL_REJECTED");
    assert.ok((await rpc.request(7, "tool.approve", ref)).error);
    assert.equal(decisions, 1);
    assert.equal(sent, Number(approved));
    assert.equal(queue.pendingCount, 0);
    await rpc.end();
  });
}

for (const operation of ["agent.cancel", "session.close", "shutdown", "EOF"]) {
  test("a committed turn stays completed on late " + operation, async () => {
    const rpc = connect(host({
      async prompt({ signal }) {
        await once(signal, "abort");
        return { ...result, committed: true as const };
      },
    }));
    await rpc.open();
    const ids = await rpc.start();
    if (operation === "EOF") rpc.source.end();
    else if (operation === "agent.cancel") {
      assert.deepEqual((await rpc.request(3, operation, ids)).result, { ...ids, cancelRequested: true });
    } else rpc.send(3, operation, operation === "session.close" ? { sessionId } : {});
    assert.deepEqual(await rpc.event("agent.completed"), { ...ids, ...result });
    if (operation === "session.close" || operation === "shutdown")
      assert.deepEqual(await rpc.next(), { jsonrpc: "2.0", id: 3, result: null });
    await rpc.end();
  });

  test("an active task is released by " + operation, async () => {
    const trace: string[] = [];
    const rpc = connect(host({
      async prompt({ signal, emit }) {
        await once(signal, "abort");
        trace.push("aborted");
        emit({ type: "message.delta", text: "stale" });
        return result;
      },
      async close() { trace.push("closed"); },
      async dispose() { trace.push("disposed"); },
    }));
    await rpc.open();
    const ids = await rpc.start();
    assert.equal((await rpc.request("another", "agent.prompt", input)).error?.data.code, "BUSY");
    assert.equal((await rpc.request("write", "proposal.apply", proposal)).error?.data.code, "BUSY");
    if (operation === "EOF") rpc.source.end();
    else if (operation === "agent.cancel") {
      assert.deepEqual((await rpc.request(3, operation, ids)).result, { ...ids, cancelRequested: true });
    } else rpc.send(3, operation, operation === "session.close" ? { sessionId } : {});
    const terminal = await rpc.event("agent.cancelled");
    assert.equal(terminal.taskId, ids.taskId);
    if (operation === "session.close" || operation === "shutdown")
      assert.deepEqual(await rpc.next(), { jsonrpc: "2.0", id: 3, result: null });
    await rpc.end();
    assert.deepEqual(trace, operation === "session.close" ? ["aborted", "closed", "disposed"] : ["aborted", "disposed"]);
  });
}

test("different sessions run concurrently and cancellation cannot cross their boundary", async () => {
  const peer = randomUUID();
  const rpc = connect(host({ async prompt({ signal }) { await once(signal, "abort"); return result; } }));
  await rpc.open();
  const first = await rpc.start();
  assert.ok((await rpc.request("open", "session.resume", { sessionId: peer })).result);
  rpc.send("peer", "agent.prompt", { ...input, sessionId: peer });
  const second = (await rpc.next()).result as object;
  assert.deepEqual(await rpc.event("agent.started"), second);
  assert.ok((await rpc.request("wrong", "agent.cancel", { ...first, sessionId: peer })).error);
  await rpc.request("cancel peer", "agent.cancel", second);
  assert.equal((await rpc.event("agent.cancelled")).sessionId, peer);
  await rpc.request("cancel first", "agent.cancel", first);
  assert.equal((await rpc.event("agent.cancelled")).sessionId, sessionId);
  await rpc.end();
});

test("a file commit requires both digests and opt-in, serializes writes and observes EOF", async () => {
  let writes = 0;
  const rpc = connect(host({
    async apply(params) {
      writes++;
      assert.equal(params.proposalId, proposal.proposalId);
      await once(params.signal, "abort");
      return { path: "main.cpp", sha256: params.targetSha256 };
    },
  }));
  await rpc.open();
  rpc.send(undefined, "proposal.apply", proposal);
  for (const extra of [{ approved: false }, { targetSha256: "x" }, { path: "extra" }]) {
    assert.equal((await rpc.request("bad", "proposal.apply", { ...proposal, ...extra })).error?.code, -32602);
  }
  rpc.source.write(frame("dupe", "proposal.apply", proposal).replace('"approved":true', '"approved":false,"approved":true'));
  assert.equal((await rpc.next()).error?.code, -32600);
  assert.equal(writes, 0);
  rpc.send(3, "proposal.apply", proposal);
  assert.equal((await rpc.request(3, "proposal.apply", proposal)).error?.data.code, "DUPLICATE_ID");
  assert.equal((await rpc.request(4, "proposal.apply", proposal)).error?.data.code, "BUSY");
  assert.equal((await rpc.request(5, "agent.prompt", input)).error?.data.code, "BUSY");
  rpc.source.end();
  assert.deepEqual((await rpc.next()).result, { path: "main.cpp", sha256: proposal.targetSha256 });
  assert.equal(writes, 1);
  await rpc.done;
});

test("oversize notifications cancel the task without forwarding a partial proposal or exception text", async () => {
  const rpc = connect(host({
    async prompt({ signal, emit }) {
      emit({ type: "message.delta", text: "x".repeat(maxOutputBytes) });
      assert.equal(signal.aborted, true);
      return result;
    },
    async apply() { throw new AgentError("PROPOSAL_STALE", "private source text"); },
    async close() { throw new Error("private exception"); },
  }));
  await rpc.open();
  await rpc.start();
  const failure = await rpc.event("agent.failed");
  assert.equal((failure.error as { code: string }).code, "OUTPUT_LIMIT");
  const stale = await rpc.request(3, "proposal.apply", proposal);
  assert.equal(stale.error?.data.code, "PROPOSAL_STALE");
  const unknown = await rpc.request(4, "session.close", { sessionId });
  assert.equal(unknown.error?.code, -32603);
  assert.ok(!JSON.stringify([stale, unknown]).includes("private"));
  await rpc.end();
});

test("wait for backpressure, dispose even on a broken stdout pipe", async () => {
  let raw = "", disposed = 0;
  const backend = host({ async dispose() { disposed++; } });
  const slow = new Writable({ highWaterMark: 1, write(chunk, _, callback) {
    setImmediate(() => { raw += chunk.toString("utf8"); callback(); });
  } });
  await serveStdio(backend, Readable.from([frame("a", "initialize", version) + frame("b", "shutdown")]), slow);
  assert.deepEqual(raw.trimEnd().split("\n").map(line => JSON.parse(line).id), ["a", "b"]);
  const broken = new Writable({ write(_chunk, _, callback) { callback(new Error("private data")); } });
  const source = new PassThrough();
  const done = serveStdio(backend, source, broken);
  source.write(frame(1, "initialize", version));
  await assert.rejects(done, { message: "Agent stdio connection failed." });
  assert.equal(disposed, 2);
});

test("a consumed approval cannot decide the next request, and cancelling releases pending approvals", async () => {
  let emit: (event: RuntimeEvent) => void;
  let calls = 0;
  const queue = new ApprovalQueue({ mode: "plan", onRequired: value => emit({ type: "approval.required", ...value }) });
  const rpc = connect(host({
    async prompt(task) {
      emit = task.emit;
      for (let i = 0; i < 2; i++) {
        await queue.authorize(task, { kind: "remote", provider: "fixture", endpoint: "https://example.invalid/v1",
          model: "test", request: { messages: [{ role: "user", content: "same" }], tools: [], maxOutputTokens: 32 } });
        calls++;
      }
      return result;
    },
    decide(value) { return queue.resolve(value, value.approved); },
    async dispose() { queue.dispose(); },
  }));
  await rpc.open();
  const ids = await rpc.start();
  const { approvalId, digest } = await rpc.event("approval.required");
  const ref = { ...ids, approvalId, digest };
  assert.ok((await rpc.request(3, "tool.approve", ref)).result);
  const next = await rpc.event("approval.required");
  assert.notEqual(next.approvalId, approvalId);
  assert.equal((await rpc.request(4, "tool.approve", ref)).error?.data.code, "APPROVAL_STALE");
  assert.equal(queue.pendingCount, 1);
  await rpc.request(5, "agent.cancel", ids);
  await rpc.event("agent.cancelled");
  assert.equal(queue.pendingCount, 0);
  assert.equal(calls, 1);
  await rpc.end();
});

test("cap opened and opening sessions, then reclaim slots after close", async () => {
  const ids = Array.from({ length: 17 }, () => randomUUID());
  const rpc = connect();
  await rpc.request(0, "initialize", version);
  for (const [index, id] of ids.entries()) rpc.send(index + 1, "session.resume", { sessionId: id });
  const replies = await Promise.all(ids.map(() => rpc.next()));
  assert.equal(replies.filter(p => p.result).length, 16);
  assert.equal(replies.find(p => p.id === 17)?.error?.data.code, "SESSION_LIMIT");
  assert.equal((await rpc.request(18, "session.resume", { sessionId: ids[0] })).error?.data.code, "BUSY");
  await rpc.request(19, "session.close", { sessionId: ids[0] });
  assert.ok((await rpc.request(20, "session.resume", { sessionId: ids.at(-1) })).result);
  await rpc.end();
});

test("a broken output pipe cancels a live task and disposes the host", async () => {
  const trace: string[] = [];
  const rpc = connect(host({
    async prompt({ signal }) {
      await once(signal, "abort");
      trace.push("cancel");
      return result;
    },
    async dispose() { trace.push("dispose"); },
  }));
  await rpc.open();
  await rpc.start();
  rpc.sink.destroy();
  await assert.rejects(rpc.done, { message: "Agent stdio connection failed." });
  assert.deepEqual(trace, ["cancel", "dispose"]);
});

for (const operation of ["agent.cancel", "session.close", "shutdown", "EOF"]) {
  test("blocked stdout does not delay " + operation, async () => {
    const source = new PassThrough();
    const sent: Packet[] = [];
    let release: (() => void) | undefined;
    let task: Parameters<ProtocolHost["prompt"]>[0] | undefined;
    const slow = new Writable({ highWaterMark: 1, write(chunk, _, callback) {
      const packet = JSON.parse(chunk.toString("utf8")) as Packet;
      sent.push(packet);
      if (packet.method === "agent.started") release = callback;
      else callback();
    } });
    const backend = host({ async prompt(request) {
      task = request;
      await once(request.signal, "abort");
      return result;
    } });
    const done = serveStdio(backend, source, slow);
    const turn = () => new Promise<void>(resolve => setImmediate(resolve));
    try {
      source.write(frame(1, "initialize", version) + frame(2, "session.create"));
      await turn();
      source.write(frame(3, "agent.prompt", input));
      await turn();
      assert.ok(task && release && slow.writableNeedDrain);
      assert.equal(task.signal.aborted, false);
      if (operation === "EOF") source.end();
      else source.write(frame(4, operation, operation === "agent.cancel" ?
        { sessionId, taskId: task.taskId } : operation === "session.close" ? { sessionId } : {}));
      await turn();
      assert.equal(task.signal.aborted, true);
      assert.equal(sent.at(-1)?.method, "agent.started");
    } finally {
      release?.();
      source.end();
      await done;
    }
    assert.deepEqual(sent.filter(p => p.method).map(p => p.method), ["agent.started", "agent.cancelled"]);
    if (operation !== "EOF") assert.ok(sent.some(p => p.id === 4 && !p.error));
  });
}

for (const overflow of [false, true]) {
  test("a late write error stays handled after " + (overflow ? "queue overflow" : "EOF"), async () => {
    let release: ((error: Error) => void) | undefined;
    let aborted = false;
    const source = new PassThrough();
    const sink = new Writable({ write(chunk, _, callback) {
      if (!overflow || JSON.parse(chunk.toString()).method === "agent.started") release = callback;
      else callback();
    } });
    const backend = host({ async prompt({ emit, signal }) {
      const text = "x".repeat(3 * 1024 * 1024);
      for (let i = 0; i < 3; i++) emit({ type: "message.delta", text });
      aborted = signal.aborted;
      return result;
    } });
    const done = assert.rejects(serveStdio(backend, source, sink), { message: "Agent stdio connection failed." });
    if (overflow) {
      source.write(frame(1, "initialize", version) + frame(2, "session.create"));
      await new Promise(resolve => setImmediate(resolve));
      source.write(frame(3, "agent.prompt", input));
      await done;
      assert.ok(aborted);
    } else {
      source.end(frame(1, "initialize", version));
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.ok(release);
    const cause = new Error("simulated pipe failure");
    release(cause);
    await done;
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(sink.errored, cause);
    assert.equal(sink.listenerCount("error"), 0);
  });
}
