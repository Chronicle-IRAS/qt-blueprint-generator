import assert from "node:assert/strict";
import { createHash, randomUUID } from "node:crypto";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import test, { type TestContext } from "node:test";
import { BlueprintHost } from "../src/host.ts";
import { AgentError, type ModelClient, type RuntimeEvent } from "../src/contracts.ts";
import type { ProposalView } from "../src/patches/index.ts";
import { SessionStore } from "../src/session/index.ts";

function fixture(t: TestContext, complete?: ModelClient["complete"]) {
  const dir = mkdtempSync(join(tmpdir(), "agent-host-"));
  const workspace = join(dir, "project");
  const file = join(workspace, "counter.cpp");
  mkdirSync(workspace);
  writeFileSync(file, "int count = 8;\n");
  const settings = { workspace, sessions: join(dir, "sessions") };
  const make = (mode: "ask" | "plan" | "agent" = "plan") => new BlueprintHost({
    ...settings, mode,
    ...(complete ? { client: {
      provider: "test", model: "fixed", endpoint: "https://model.invalid/completions",
      remote: true, complete,
    } } : {}),
  });
  const host = make();
  t.after(async () => { await host.dispose(); rmSync(dir, { recursive: true, force: true }); });
  return { host, make, file };
}

function ask(host: BlueprintHost, sessionId: string, emit: (e: RuntimeEvent) => void,
    prompt = "Inspect the current project", signal = new AbortController().signal) {
  return host.prompt({ sessionId, taskId: randomUUID(), prompt, signal, emit });
}

function decide(host: BlueprintHost, event: RuntimeEvent, approved: boolean) {
  const { sessionId, taskId, approvalId, digest } = event;
  return host.decide({
    sessionId: String(sessionId), taskId: String(taskId), approvalId: String(approvalId),
    digest: String(digest), approved,
  });
}

test("offline inspection works without session credentials or a model", async t => {
  const { host } = fixture(t);
  assert.equal((await host.inspect() as { fileCount: number }).fileCount, 1);
  const { sessionId } = await host.create();
  await assert.rejects(ask(host, sessionId, () => {}), { code: "MODEL_REQUIRED" });
  await host.close(sessionId);
  await host.dispose();
  await assert.rejects(host.create(), { code: "DISPOSED" });
});

test("remote permission is single-use and is never inherited by another window", async t => {
  let calls = 0;
  const { host, make } = fixture(t, async () => {
    calls++;
    return { content: "OK" };
  });
  const { sessionId } = await host.create();
  const other = make();
  t.after(() => other.dispose());
  await other.resume(sessionId);
  const consent = (approved: boolean) => (event: RuntimeEvent) => {
    if (event.type !== "approval.required") return;
    assert.equal(decide(other, event, true), false);
    assert.equal(decide(host, event, approved), true);
    assert.equal(decide(host, event, true), false);
  };
  await assert.rejects(ask(host, sessionId, consent(false)), { code: "APPROVAL_REJECTED" });
  await assert.rejects(ask(host, sessionId, consent(true), "Authorization: Bearer abcdefghijklmno"),
    error => error instanceof AgentError && !error.message.includes("abcdefghijklmno"));
  assert.equal(calls, 0);
  assert.equal((await ask(host, sessionId, consent(true))).text, "OK");
  await assert.rejects(ask(other, sessionId, () => assert.fail("stale client attempted approval")),
    { code: "SESSION_CONFLICT" });
  assert.equal(calls, 1);
});

test("local edits while waiting for approval or a reply invalidate the turn", async t => {
  let calls = 0;
  const { host, file } = fixture(t, async () => {
    calls++;
    writeFileSync(file, "int count = 8; // edited during response\n");
    return { content: "Stale answer" };
  });
  const { sessionId } = await host.create();
  const before = (event: RuntimeEvent) => {
    if (event.type !== "approval.required") return;
    writeFileSync(file, "int count = 8; // reviewed locally\n");
    decide(host, event, true);
  };
  await assert.rejects(ask(host, sessionId, before), { code: "STALE_PROJECT" });
  assert.equal(calls, 0);
  await assert.rejects(ask(host, sessionId, e => {
    if (e.type === "approval.required") decide(host, e, true);
  }), { code: "STALE_PROJECT" });
  assert.equal(calls, 1);
  assert.match(readFileSync(file, "utf8"), /edited during response/);
  await host.close(sessionId);
  const restored = await host.resume(sessionId);
  assert.deepEqual(restored.history, []);
  assert.equal(restored.workspaceChanged, true);
});

test("cancelling at approval neither dispatches nor leaves a usable decision", async t => {
  let calls = 0;
  const { host } = fixture(t, async () => { calls++; return { content: "Unexpected" }; });
  const { sessionId } = await host.create();
  const ctl = new AbortController();
  let pending: RuntimeEvent | undefined;
  await assert.rejects(ask(host, sessionId, event => {
    if (event.type === "approval.required") {
      pending = event;
      ctl.abort();
    }
  }, "Inspect project", ctl.signal), { code: "CANCELLED" });
  assert.ok(pending);
  assert.equal(decide(host, pending, true), false);
  assert.equal(calls, 0);
  await host.close(sessionId);
  assert.deepEqual((await host.resume(sessionId)).history, []);
});

test("a cancellation arriving after checkpoint publication cannot undo a saved turn", async t => {
  const { host } = fixture(t, async () => ({ content: "Saved answer" }));
  const { sessionId } = await host.create();
  const ctl = new AbortController();
  const save = SessionStore.prototype.save;
  // Reproduce a cancellation between a successful rename and the host resuming.
  t.mock.method(SessionStore.prototype, "save", async function (this: SessionStore, ...args: Parameters<typeof save>) {
    const saved = await save.apply(this, args);
    ctl.abort();
    return saved;
  });
  const reply = await ask(host, sessionId, event => {
    if (event.type === "approval.required") decide(host, event, true);
  }, "Keep this turn", ctl.signal);
  assert.equal(ctl.signal.aborted, true);
  assert.equal(reply.committed, true);
  assert.equal(reply.text, "Saved answer");
  await host.close(sessionId);
  assert.deepEqual((await host.resume(sessionId)).history, [{ user: "Keep this turn", assistant: reply.text }]);
});

test("a prompt rejected during validation invalidates the previous preview", async t => {
  let calls = 0;
  const { make, file } = fixture(t, async () => {
    if (++calls > 1) return { content: "Preview ready" };
    return { content: "", toolCalls: [{ id: "edit", name: "propose_patch", arguments: {
      path: "counter.cpp", baseSha256: createHash("sha256").update(readFileSync(file)).digest("hex"),
      oldText: "count = 8", newText: "count = 9",
    } }] };
  });
  const host = make("agent");
  t.after(() => host.dispose());
  const { sessionId } = await host.create();
  let preview: ProposalView | undefined;
  await ask(host, sessionId, event => {
    if (event.type === "approval.required") decide(host, event, true);
    if (event.type === "tool.completed" && !event.isError) preview = event.result as ProposalView;
  });
  assert.ok(preview?.diff);
  await assert.rejects(ask(host, sessionId, () => assert.fail("approval for invalid text"),
    "Authorization: Bearer synthetic-test-only"), { code: "SENSITIVE_FILE" });
  assert.equal(calls, 2);
  const { proposalId, baseSha256, targetSha256 } = preview;
  await assert.rejects(host.apply({ sessionId, proposalId, baseSha256, targetSha256, approved: true,
    signal: new AbortController().signal }), { code: "PERMISSION_DENIED" });
  assert.equal(readFileSync(file, "utf8"), "int count = 8;\n");
});
