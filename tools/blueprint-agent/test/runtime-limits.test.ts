import assert from "node:assert/strict";
import test from "node:test";
import { AgentError, type ModelClient, type ModelReply, type RuntimeEvent, type Tool } from "../src/contracts.ts";
import { BlueprintRuntime } from "../src/runtime.ts";

const task = { sessionId: "s", taskId: "t", prompt: "Inspect the project." };
const call = { id: "one", name: "inspect", arguments: { x: 1, y: { a: true, b: 2 } } };
const other = { ...call, id: "two", arguments: { x: 2 } };
const tool: Tool = {
  name: "inspect", description: "Inspect project data", access: "read",
  parameters: { type: "object", additionalProperties: true }, execute: async () => "done",
};
const usage = { inputTokens: 24, outputTokens: 8, cacheReadTokens: 0, cacheWriteTokens: 0 };

function deferred<T>() {
  let resolve!: (value: T) => void;
  let reject!: (error: Error) => void;
  const promise = new Promise<T>((done, fail) => { resolve = done; reject = fail; });
  return { promise, resolve, reject };
}

function client(complete: ModelClient["complete"]): ModelClient {
  return { remote: false, endpoint: "", provider: "unit", model: "test", complete };
}

test("request and token budgets stop before tools, including exhaustion reported after dispatch", async () => {
  for (const [limits, code, count] of [
    [{ maxTokens: 1 }, "TOKEN_BUDGET", 0],
    [{ maxRequests: 1 }, "REQUEST_BUDGET", 1],
    [{ maxTokens: 1020 }, "TOKEN_BUDGET", 1], // Reported cost exceeds the budget.
    [{ maxTokens: 1024 }, "TOKEN_BUDGET", 1], // One token cannot fund a continuation.
    [{ maxOutputTokens: 7 }, "TOKEN_BUDGET", 1],
  ] as const) {
    const events: RuntimeEvent[] = [];
    let calls = 0;
    let approvals = 0;
    const runtime = new BlueprintRuntime({
      limits, tools: [tool], authorize: async () => { approvals++; },
      client: { ...client(async () => {
        calls++;
        return { content: "", toolCalls: [call, other], usage: { ...usage, inputTokens: 1015 } };
      }), remote: true },
    });
    await assert.rejects(runtime.prompt({ ...task, emit: e => events.push(e) }), { code });
    assert.equal(calls, count);
    assert.equal(approvals, count);
    assert.equal(events.filter(e => e.type === "usage.updated").length, count);
    assert.equal(events.at(-1)?.type, "agent.failed");
    assert.equal(events.some(e => e.type.startsWith("tool.")), false);
  }
});

test("fallback estimates are disclosed and reserve output against the remaining token budget", async () => {
  const events: RuntimeEvent[] = [];
  let estimate = -1;
  let cap = -1;
  const runtime = new BlueprintRuntime({
    limits: { maxTokens: 1024, maxOutputTokens: 2048 },
    client: client(async ({ messages, tools, maxOutputTokens }) => {
      estimate = Math.ceil(Buffer.byteLength(JSON.stringify({ messages, tools })) / 4);
      cap = maxOutputTokens;
      return { content: "一二三四", reasoning: "1234" };
    }),
  });
  const result = await runtime.prompt({ ...task, emit: e => events.push(e) });
  assert.equal(cap, 1024 - estimate);
  assert.deepEqual(result.usage, { ...usage, inputTokens: estimate, outputTokens: 4 });
  assert.equal(events.find(e => e.type === "usage.updated")?.estimated, true);
  assert.doesNotMatch(JSON.stringify([result, events]), /1234/);
  for (const limits of [{ timeoutMs: 0 }, { timeoutMs: 2 ** 31 }, { maxRepeat: NaN }, { maxSteps: 1.5 }]) {
    assert.throws(() => new BlueprintRuntime({ client: client(async () => ({ content: "" })), limits }), { code: "INVALID_PARAMS" });
  }
});

test("a same-batch step cap and a cross-turn canonical repeat cap each stop the Pi loop", async () => {
  for (const steps of [true, false]) {
    let calls = 0;
    let approvals = 0;
    let executions = 0;
    const events: RuntimeEvent[] = [];
    const runtime = new BlueprintRuntime({
      limits: steps ? { maxSteps: 1 } : { maxRepeat: 1 },
      client: client(async () => {
        calls++;
        const repeat = { ...call, id: "different", arguments: { y: { b: 2, a: true }, x: 1 } };
        return { content: "", toolCalls: steps ? [call, other] : [calls === 1 ? call : repeat] };
      }),
      authorize: async () => { approvals++; },
      tools: [{ ...tool, execute: async () => ++executions }],
    });
    await assert.rejects(runtime.prompt({ ...task, emit: e => events.push(e) }), { code: steps ? "MAX_STEPS" : "REPEATED_TOOL" });
    assert.equal(calls, steps ? 1 : 2);
    assert.equal(approvals, 1);
    assert.equal(executions, 1);
    assert.deepEqual(events.filter(e => e.type.startsWith("tool.")).map(e => e.type), ["tool.started", "tool.completed"]);
  }
});

test("a non-cooperative model can be cancelled without leaking late events to a new task", async () => {
  const entered = deferred<void>();
  const pending = deferred<ModelReply>();
  let sendLate!: (text: string) => void;
  let modelSignal!: AbortSignal;
  const events: RuntimeEvent[] = [];
  let calls = 0;
  const runtime = new BlueprintRuntime({ client: client(async (_request, signal, delta) => {
    if (++calls > 1) return { content: "fresh" };
    modelSignal = signal;
    sendLate = delta;
    entered.resolve();
    return pending.promise;
  }) });
  const first = runtime.prompt({ ...task, emit: e => events.push(e) });
  await entered.promise;
  await assert.rejects(runtime.prompt(task), { code: "BUSY" });
  assert.equal(runtime.cancel("different"), false);
  assert.equal(runtime.cancel(task.taskId), true);
  assert.equal(runtime.cancel(task.taskId), false);
  await assert.rejects(first, { code: "CANCELLED" });
  assert.ok(modelSignal.aborted);
  const result = await runtime.prompt({ ...task, taskId: "fresh" });
  assert.equal(result.text, "fresh");
  assert.equal(result.requests, 1);
  sendLate("stale");
  pending.reject(new Error("late"));
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(events.map(e => e.type), ["agent.started", "agent.cancelled"]);
  assert.equal(runtime.cancel(task.taskId), false);
  runtime.dispose();
  runtime.dispose();
  await assert.rejects(runtime.prompt(task), { code: "DISPOSED" });
});

test("external cancellation during tool approval or execution stops all later actions", async () => {
  for (const approving of [true, false]) {
    const controller = new AbortController();
    const entered = deferred<void>();
    const events: RuntimeEvent[] = [];
    let approvals = 0;
    let executions = 0;
    let calls = 0;
    function hang(): Promise<never> {
      entered.resolve();
      return new Promise(() => {});
    }
    const runtime = new BlueprintRuntime({
      client: client(async () => { calls++; return { content: "", toolCalls: [call, other] }; }),
      authorize: async () => {
        approvals++;
        if (approving) await hang();
      },
      tools: [{ ...tool, execute: async () => { executions++; return hang(); } }],
    });
    const active = runtime.prompt({ ...task, signal: controller.signal, emit: e => events.push(e) });
    await entered.promise;
    controller.abort(new Error("private cancellation detail"));
    await assert.rejects(active, { code: "CANCELLED" });
    assert.equal(calls, 1);
    assert.equal(approvals, 1);
    assert.equal(executions, approving ? 0 : 1);
    assert.deepEqual(events.slice(-3).map(e => e.type), ["tool.started", "tool.completed", "agent.cancelled"]);
    assert.doesNotMatch(JSON.stringify(events), /private cancellation/);
    await assert.rejects(runtime.prompt({ ...task, signal: controller.signal }), { code: "CANCELLED" });
    assert.equal(calls, 1);
  }
});

test("timeout and disposal interrupt context or remote approval without dispatch", async () => {
  for (const disposing of [true, false]) {
    const entered = deferred<void>();
    const events: RuntimeEvent[] = [];
    let calls = 0;
    function hang(): Promise<never> {
      entered.resolve();
      return new Promise(() => {});
    }
    const runtime = new BlueprintRuntime({
      limits: { timeoutMs: disposing ? 5_000 : 50 },
      client: { ...client(async () => { calls++; return { content: "unused" }; }), remote: true },
      context: disposing ? async () => "" : hang,
      authorize: hang,
    });
    const active = runtime.prompt({ ...task, emit: e => events.push(e) });
    await entered.promise;
    if (disposing) runtime.dispose();
    await assert.rejects(active, { code: disposing ? "CANCELLED" : "TIMEOUT" });
    assert.equal(calls, 0);
    assert.deepEqual(events.map(e => e.type), ["agent.started", disposing ? "agent.cancelled" : "agent.failed"]);
  }
});

test("malformed replies, stream mismatch and private diagnostics fail without tools or retries", async () => {
  const bad: ModelClient["complete"][] = [
    async () => ({ content: " " }),
    async () => ({ content: "", toolCalls: [call, call] }),
    async () => ({ content: "", toolCalls: [{ ...call, arguments: { step: NaN } }] }),
    async () => ({ content: "bad", usage: { ...usage, inputTokens: -1 } }),
    async (_request, _signal, delta) => { delta("a"); return { content: "different" }; },
  ];
  for (const [index, complete] of [...bad, async () => { throw new Error("private detail"); }].entries()) {
    const events: RuntimeEvent[] = [];
    const runtime = new BlueprintRuntime({ client: client(complete), tools: [tool] });
    await assert.rejects(runtime.prompt({ ...task, emit: e => events.push(e) }), {
      code: index < bad.length ? "INVALID_MODEL_RESPONSE" : "MODEL_ERROR",
    });
    assert.equal(events.some(e => e.type.startsWith("tool.")), false);
    assert.equal(events.at(-1)?.type, "agent.failed");
    assert.equal(events.filter(e => e.type === "agent.failed").length, 1);
    assert.doesNotMatch(JSON.stringify(events), /private detail/);
  }
});

test("event failure aborts the runtime before a further dispatch", async () => {
  let calls = 0;
  const runtime = new BlueprintRuntime({ client: client(async () => { calls++; return { content: "unused" }; }) });
  await assert.rejects(runtime.prompt({ ...task, emit: () => { throw new Error("do not leak"); } }),
    (reason: unknown) => reason instanceof AgentError && reason.code === "EVENT_ERROR");
  assert.equal(calls, 0);
});

test("cancelling on tool.started still closes that call and never asks for access", async () => {
  const events: RuntimeEvent[] = [];
  let approvals = 0;
  const runtime = new BlueprintRuntime({
    client: client(async () => ({ content: "", toolCalls: [call, other] })),
    authorize: async () => { approvals++; }, tools: [tool],
  });
  await assert.rejects(runtime.prompt({ ...task, emit: event => {
    events.push(event);
    if (event.type === "tool.started") runtime.cancel(task.taskId);
  } }), { code: "CANCELLED" });
  assert.equal(approvals, 0);
  assert.deepEqual(events.slice(-3).map(e => e.type), ["tool.started", "tool.completed", "agent.cancelled"]);
  assert.equal(events.at(-2)?.isError, true);
});

test("failed context loading stays local, and the next task starts cleanly", async () => {
  let loads = 0, calls = 0;
  const runtime = new BlueprintRuntime({
    context: async () => {
      if (++loads === 1) throw new Error("private project path");
      return "ready";
    },
    client: client(async () => { calls++; return { content: "done" }; }),
  });
  const events: RuntimeEvent[] = [];
  await assert.rejects(runtime.prompt({ ...task, emit: e => events.push(e) }), { code: "CONTEXT_ERROR" });
  assert.equal(calls, 0);
  assert.doesNotMatch(JSON.stringify(events), /private project path/);
  assert.equal((await runtime.prompt(task)).text, "done");
  assert.equal(calls, 1);
});

test("resumed history fits both UTF-8 token estimates and character limits, keeping newest pairs", async () => {
  let seen: string[] = [];
  let cap = 0;
  let expected = 0;
  const runtime = new BlueprintRuntime({
    limits: { maxTokens: 512 },
    client: client(async ({ messages, tools, maxOutputTokens }) => {
      seen = messages.slice(1).map(m => m.content);
      cap = maxOutputTokens;
      expected = 512 - Math.ceil(Buffer.byteLength(JSON.stringify({ messages, tools })) / 4);
      return { content: "done" };
    }),
  });
  await runtime.prompt({ ...task, history: [
    { user: "first", assistant: "expired" },
    { user: "older", assistant: "项".repeat(680) },
    { user: "recent", assistant: "新内容" },
  ] });
  assert.deepEqual(seen, ["recent", "新内容", task.prompt]);
  assert.equal(cap, expected);
});

test("the continuation floor excludes optional history and changeable project context", async () => {
  let calls = 0, tools = 0;
  const runtime = new BlueprintRuntime({
    limits: { maxTokens: 1024 }, tools: [{ ...tool, execute: async () => ++tools }],
    authorize: async () => {},
    context: async () => calls ? "" : "x".repeat(1200),
    client: client(async () => ++calls === 1
      ? { content: "", toolCalls: [call], usage: { ...usage, inputTokens: 680 } }
      : { content: "done", usage }),
  });
  const result = await runtime.prompt({ ...task, history: [{ user: "a".repeat(1000), assistant: "old" }] });
  assert.equal(tools, 1);
  assert.equal(result.requests, 2);
});
