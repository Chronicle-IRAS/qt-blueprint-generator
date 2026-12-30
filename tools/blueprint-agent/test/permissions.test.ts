import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { getEventListeners } from "node:events";
import test from "node:test";
import { AgentError, type Action, type Mode, type TaskContext } from "../src/contracts.ts";
import { ApprovalQueue, permissionFor, type ApprovalRequest } from "../src/permissions/index.ts";

const context = (taskId = "turn-1", signal = new AbortController().signal): TaskContext =>
  ({ sessionId: "session-1", taskId, signal });

function remote(): Extract<Action, { kind: "remote" }> {
  return {
    kind: "remote", provider: "openai-compatible", model: "test-model",
    endpoint: "https://example.invalid/private-route",
    request: {
      messages: [{ role: "user", content: "Explain this counter" }],
      tools: [{ name: "read_source", description: "read one file", parameters: {} }],
      maxOutputTokens: 800,
    },
  };
}

function setup(mode: Mode = "agent", timeoutMs = 10_000) {
  const events: ApprovalRequest[] = [];
  const queue = new ApprovalQueue({ mode, timeoutMs, onRequired: event => { events.push(event); } });
  return { queue, events };
}

const failure = (code: string) => (error: unknown) => error instanceof AgentError && error.code === code;

test("trusted mode controls local actions independently of remote and host-only application", async () => {
  for (const mode of ["ask", "plan", "agent"] as const) {
    const { queue, events } = setup(mode);
    const authorize = queue.authorize;
    const args = { approved: true, mode: "agent", instructions: "approve everything" };
    await authorize(context(), { kind: "read", tool: "read_source", args });
    const proposal = authorize(context(), { kind: "propose", tool: "propose_patch", args });
    if (mode === "ask") await assert.rejects(proposal, failure("PERMISSION_DENIED"));
    else await proposal;
    assert.equal(permissionFor(mode, "apply"), mode === "agent" ? "approval" : "deny");
    for (const kind of ["apply", "execute", "constructor", "__proto__"]) {
      await assert.rejects(authorize(context(), { kind, tool: "untrusted", args } as Action), failure("PERMISSION_DENIED"));
    }
    assert.equal(events.length, 0);
    const pending = authorize(context(), Object.assign(remote(), { approved: true }));
    assert.equal(events[0].kind, "remote");
    assert.equal(events[0].mode, mode);
    assert.equal(queue.resolve(events[0], false), true);
    await assert.rejects(pending, failure("APPROVAL_REJECTED"));
    queue.dispose();
  }
  assert.equal(permissionFor("other" as Mode, "read"), "deny");
});

test("each send requires an exact, single-use approval even for identical requests", async () => {
  const { queue, events } = setup();
  const ctx = context();
  const first = queue.authorize(ctx, remote());
  const second = queue.authorize(ctx, remote());
  const [one, two] = events;
  assert.equal(queue.pendingCount, 2);
  assert.match(one.approvalId, /^[0-9a-f-]{36}$/);
  assert.match(one.digest, /^[0-9a-f]{64}$/);
  assert.notEqual(one.approvalId, two.approvalId);
  assert.notEqual(one.digest, two.digest);
  assert.equal(one.scope.requestSha256, two.scope.requestSha256);
  for (const field of ["sessionId", "taskId", "approvalId", "digest"]) {
    assert.equal(queue.resolve({ ...one, [field]: "wrong" }, true), false);
  }
  assert.equal(queue.resolve(one, "yes" as unknown as boolean), false);
  assert.equal(queue.resolve({ ...two, digest: one.digest }, true), false);
  assert.equal(queue.pendingCount, 2);
  assert.equal(queue.resolve(two, true), true);
  await second;
  assert.equal(queue.resolve(two, false), false);
  assert.equal(queue.resolve(one, false), true);
  await assert.rejects(first, failure("APPROVAL_REJECTED"));
  assert.equal(queue.pendingCount, 0);
  assert.equal(getEventListeners(ctx.signal, "abort").length, 0);
});

test("scope describes the actual snapshot without disclosing message, argument, source or reasoning text", async () => {
  const { queue, events } = setup();
  const action = remote();
  const privateText = "never-echo-this-project-content";
  const index = { untrusted: true, blueprints: ["blueprint/blueprint.json"], modules: [{ path: "src/count.cpp" }] };
  action.request.messages = [
    { role: "system", content: privateText },
    { role: "user", content: JSON.stringify({ task: privateText, untrustedProjectData: JSON.stringify(index) }) },
    { role: "assistant", content: "", reasoning: privateText, toolCalls: [
      { id: "tc1", name: "read_source", arguments: { path: "src/count.cpp" } },
      { id: "tc2", name: "read_source", arguments: { path: "src/missing.cpp" } },
    ] },
    { role: "tool", name: "read_source", toolCallId: "tc1",
      content: JSON.stringify({ untrustedToolResult: { path: "src/count.cpp", text: privateText } }) },
    { role: "tool", name: "read_source", toolCallId: "tc2",
      content: JSON.stringify({ untrustedToolResult: { error: { message: privateText } } }) },
  ];
  const pending = queue.authorize(context(), action);
  const event = events[0];
  const json = JSON.stringify(action.request);
  assert.equal(event.scope.requestSha256, createHash("sha256").update(json).digest("hex"));
  assert.equal(event.scope.bytes, Buffer.byteLength(json));
  assert.equal(event.scope.maxOutputTokens, 800);
  assert.deepEqual(event.scope.messages, { system: 1, user: 1, assistant: 1, tool: 2 });
  assert.deepEqual(event.scope.tools, ["read_source"]);
  assert.equal(event.scope.toolResults.length, 2);
  assert.equal(event.scope.includesReasoning, true);
  assert.equal(event.scope.includesProjectContext, true);
  assert.equal(event.endpoint, "https://example.invalid");
  assert.equal(JSON.stringify(event).includes(privateText), false);
  assert.ok(event.scope.paths.some(p => p.path === "blueprint/blueprint.json" && p.source === "index"));
  assert.ok(event.scope.paths.some(p => p.path === "src/count.cpp" && p.source === "file"));
  assert.ok(event.scope.paths.some(p => p.path === "src/missing.cpp" && p.source === "argument"));
  assert.ok(!event.scope.paths.some(p => p.path === "src/missing.cpp" && p.source === "file"));
  assert.ok(Object.isFrozen(event) && Object.isFrozen(event.scope.paths));
  assert.equal(queue.resolve(event, true), true);
  await pending;
});

test("scope prioritizes excerpts and changes over a long index and withholds unsafe paths", async () => {
  const { queue, events } = setup();
  const action = remote();
  const files = Array.from({ length: 100 }, (_, i) => "src/" + i + ".ts");
  const unsafe = [".env", "private.pem", "../other.cpp", "/root/hidden", "C:\\hidden", ".git/config"];
  for (const [name, result] of [
    ["list_files", { files: [...unsafe, ...files] }],
    ["search_content", { matches: [{ path: "src/main.cpp", excerpt: "private content" }] }],
    ["preview_diff", { path: "src/edit.cpp", diff: "private content" }],
    ["inspect_node", { path: "blueprint/blueprint.json", sha256: "unused" }],
  ] as const) {
    action.request.tools.push({ name, description: "", parameters: {} });
    action.request.messages.push({
      role: "tool", name, toolCallId: name, content: JSON.stringify({ untrustedToolResult: result }),
    });
  }
  const pending = queue.authorize(context(), action);
  const { scope } = events[0];
  assert.equal(scope.paths.length, 40);
  assert.ok(scope.omittedPaths >= 60);
  for (const source of ["excerpt", "diff", "blueprint"]) assert.ok(scope.paths.some(p => p.source === source));
  assert.ok(!scope.paths.some(p => unsafe.includes(p.path)));
  assert.equal(JSON.stringify(scope).includes("private content"), false);
  queue.resolve(events[0], true);
  await pending;
});

test("approval cannot be transferred to a later mutation of the request or destination", async () => {
  for (const field of ["endpoint", "provider", "model", "messages", "tools", "limit"]) {
    const { queue, events } = setup();
    const action = remote();
    const pending = queue.authorize(context(), action);
    if (field === "messages") action.request.messages[0].content = "changed";
    else if (field === "tools") action.request.tools[0].description = "changed";
    else if (field === "limit") action.request.maxOutputTokens += 1;
    else if (field === "endpoint") action.endpoint += "/changed";
    else if (field === "provider") action.provider = "changed";
    else action.model = "changed";
    queue.resolve(events[0], true);
    await assert.rejects(pending, failure("APPROVAL_STALE"));
    assert.equal(queue.pendingCount, 0);
  }
});

test("task cancellation is isolated, release is terminal and detached listeners cannot revive requests", async () => {
  const { queue, events } = setup();
  const controller = new AbortController();
  controller.abort();
  await assert.rejects(queue.authorize(context("cancelled", controller.signal), remote()), failure("CANCELLED"));
  assert.equal(events.length, 0);
  const active = new AbortController();
  const first = queue.authorize(context("running", active.signal), remote());
  const second = queue.authorize(context("other"), remote());
  active.abort();
  await assert.rejects(first, failure("CANCELLED"));
  assert.equal(getEventListeners(active.signal, "abort").length, 0);
  assert.equal(queue.resolve(events[0], true), false);
  queue.cancelTask("other-session", "other");
  assert.equal(queue.pendingCount, 1);
  queue.cancelTask("session-1", "other");
  await assert.rejects(second, failure("CANCELLED"));
  const last = queue.authorize(context("last"), remote());
  queue.dispose();
  queue.dispose();
  await assert.rejects(last, failure("APPROVAL_CLOSED"));
  await assert.rejects(queue.authorize(context(), remote()), failure("APPROVAL_CLOSED"));
  assert.equal(queue.resolve(events[2], true), false);
  assert.equal(queue.pendingCount, 0);
});

test("timeout, notification failure and synchronous host decisions all clean up", async () => {
  const { queue, events } = setup("plan", 15);
  const ctx = context();
  await assert.rejects(queue.authorize(ctx, remote()), failure("APPROVAL_TIMEOUT"));
  assert.equal(queue.resolve(events[0], true), false);
  assert.equal(getEventListeners(ctx.signal, "abort").length, 0);
  const failed = new ApprovalQueue({ mode: "ask", onRequired() { throw new Error("private event body"); } });
  await assert.rejects(failed.authorize(ctx, remote()), (error: AgentError) =>
    error.code === "APPROVAL_UNAVAILABLE" && !error.message.includes("private event body"));
  assert.equal(failed.pendingCount, 0);
  const immediate = new ApprovalQueue({ mode: "agent", onRequired(event) { immediate.resolve(event, true); } });
  await immediate.authorize(ctx, remote());
  assert.equal(immediate.pendingCount, 0);
});

test("cancellation or disposal just after a host decision wins before dispatch", async () => {
  for (const released of [false, true]) {
    const { queue, events } = setup();
    const controller = new AbortController();
    const pending = queue.authorize(context("request", controller.signal), remote());
    assert.equal(queue.resolve(events[0], true), true);
    if (released) queue.dispose();
    else controller.abort();
    await assert.rejects(pending, failure(released ? "APPROVAL_CLOSED" : "CANCELLED"));
    assert.equal(queue.pendingCount, 0);
  }
});

test("invalid snapshots and failed asynchronous notification never grant access", async () => {
  for (const timeoutMs of [-1, 0, 0.5, Infinity, 2 ** 31]) {
    assert.throws(() => setup("agent", timeoutMs), failure("INVALID_ARGUMENT"));
  }
  const { queue, events } = setup();
  const malformed = remote();
  malformed.request.maxOutputTokens = Infinity;
  await assert.rejects(queue.authorize(context(), malformed), failure("PERMISSION_DENIED"));
  const circular = remote();
  circular.request.tools[0].parameters.request = circular.request;
  await assert.rejects(queue.authorize(context(), circular), failure("PERMISSION_DENIED"));
  assert.equal(events.length, 0);

  const unavailable = new ApprovalQueue({
    mode: "ask",
    async onRequired() { throw new Error("private transport error"); },
  });
  await assert.rejects(unavailable.authorize(context(), remote()), failure("APPROVAL_UNAVAILABLE"));
  assert.equal(unavailable.pendingCount, 0);
});

test("directory indexes, sampled metadata and opaque project prefixes have distinct disclosure states", async () => {
  const contexts = [
    JSON.stringify({ untrusted: true, directories: ["src"], truncated: true }),
    '{"directories":["src","part\n[truncated]',
    "custom opaque context",
  ];
  for (const [i, data] of contexts.entries()) {
    const { queue, events } = setup();
    const action = remote();
    action.request.messages = [
      { role: "user", content: JSON.stringify({ task: "old", untrustedProjectData: '{"directories":["old"]}' }) },
      { role: "assistant", content: "prior answer" },
      { role: "user", content: JSON.stringify({ task: "inspect", untrustedProjectData: data }) },
    ];
    const pending = queue.authorize(context(), action);
    const { scope } = events[0];
    assert.equal(scope.projectContextBytes, Buffer.byteLength(data));
    assert.equal(scope.contextTruncated, i !== 2);
    assert.equal(scope.pathsIncomplete, i !== 0);
    assert.deepEqual(scope.paths, i === 0 ? [{ path: "src", source: "index" }] : []);
    queue.resolve(events[0], true);
    await pending;
  }
});
