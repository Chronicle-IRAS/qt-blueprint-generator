import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline/promises";
import { PassThrough } from "node:stream";
import { test, type TestContext } from "node:test";
import { fileURLToPath } from "node:url";
import { closeTerminal, conversation, terminalQuestion } from "../src/cli/index.ts";
import { options } from "../src/cli/options.ts";
import { BlueprintHost } from "../src/host.ts";

const entry = fileURLToPath(new URL("../src/cli.ts", import.meta.url));
const synthetic = "test-only-cli-value";
const loopback = ["--provider", "deepseek", "--endpoint", "http://127.0.0.1/chat", "--model", "test"];
const base = ["--workspace", tmpdir()];

function cli(args: string[], input = "", extra: Record<string, string> = {}) {
  const result = spawnSync(process.execPath, [entry, ...args], {
    input, encoding: "utf8", timeout: 20_000, windowsHide: true,
    env: { SystemRoot: process.env.SystemRoot, TEMP: tmpdir(), TMP: tmpdir(), TMPDIR: tmpdir(), ...extra },
  });
  assert.ifError(result.error);
  assert.doesNotMatch(result.stdout + result.stderr, new RegExp(synthetic));
  return result;
}

function fixture(t: TestContext) {
  const dir = mkdtempSync(join(tmpdir(), "agent-cli-"));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const workspace = join(dir, "project");
  mkdirSync(workspace);
  return { workspace, sessions: join(dir, "sessions") };
}

test("CLI options bind explicit capabilities, limits and session mode", () => {
  const defaults = options(["serve", ...base]);
  assert.equal(defaults.mode, "plan");
  assert.equal(defaults.provider, undefined);
  const parsed = options(["serve", ...base, ...loopback, "--mode", "ask", "--stream", "off",
    "--thinking", "on", "--tools", "off", "--stream-usage", "off", "--max-tokens-field", "max_tokens",
    "--max-requests", "2", "--max-output-tokens", "123", "--max-tokens", "500", "--max-repeat", "1",
    "--max-steps", "4", "--max-context-chars", "300", "--timeout-ms", "45"]);
  assert.equal(parsed.mode, "ask");
  assert.deepEqual(parsed.limits, {
    maxRequests: 2, maxOutputTokens: 123, maxTokens: 500, maxRepeat: 1,
    maxSteps: 4, maxContextChars: 300, timeoutMs: 45,
  });
  assert.deepEqual(parsed.provider, {
    provider: "deepseek", endpoint: "http://127.0.0.1/chat", model: "test", stream: false, tools: false,
    thinking: true, includeStreamUsage: false, maxTokensField: "max_tokens", timeoutMs: 45,
  });
  for (const args of [
    ["serve", "--workspace", "."], ["serve", ...base, ...base], ["inspect", ...base, ...loopback],
    ["serve", ...base, "--endpoint", "http://127.0.0.1/chat"], ["prompt", ...base],
    ["serve", ...base, "--max-tokens", "0"], ["serve", ...base, "--max-steps", "2e2"],
    ["serve", ...base, "--timeout-ms", "2147483648"], ["serve", ...base, "--mode", "auto"],
    ["serve", ...base, ...loopback, "--stream", "yes"], ["serve", ...base, ...loopback, "--yes"],
  ]) assert.throws(() => options(args), { code: "INVALID_ARGUMENT" });
});

test("help, invalid flags and piped approvals never start a model", () => {
  const help = cli(["--help"]);
  assert.equal(help.status, 0);
  assert.match(help.stdout, /BLUEPRINT_AGENT_API_KEY/);
  for (const flags of [["--api-key", synthetic], ["--key=" + synthetic], ["--auto-approve", "on"]]) {
    const rejected = cli(["serve", ...base, ...loopback, ...flags]);
    assert.equal(rejected.status, 1);
    assert.equal(rejected.stdout, "");
    assert.match(rejected.stderr, /INVALID_ARGUMENT/);
  }
  const piped = cli(["prompt", ...base, ...loopback], "ask\nyes\nyes\n");
  assert.equal(piped.status, 1);
  assert.match(piped.stderr, /TTY_REQUIRED/);
  assert.equal(piped.stdout, "");
});

test("only the explicit environment key enables HTTPS, never HTTP or inherited SDK keys", () => {
  const https = ["serve", ...base, "--provider", "openai-compatible", "--model", "test",
    "--endpoint", "https://model.invalid/chat"];
  const ignored = cli(https, "", { OPENAI_API_KEY: synthetic, DEEPSEEK_API_KEY: synthetic });
  assert.match(ignored.stderr, /INVALID_CONFIG/);
  const env = { BLUEPRINT_AGENT_API_KEY: synthetic };
  assert.match(cli(["serve", ...base, ...loopback], "", env).stderr, /INVALID_CONFIG/);
  // EOF only. No session or model request is ever submitted.
  assert.equal(cli(https, "", env).status, 0);
});

test("inspect prints one real restricted summary, with no file contents or session creation", t => {
  const { workspace } = fixture(t);
  mkdirSync(join(workspace, "blueprint"));
  writeFileSync(join(workspace, "blueprint", "blueprint.json"), JSON.stringify({ comment: synthetic }));
  writeFileSync(join(workspace, ".env"), synthetic);
  const result = cli(["inspect", "--workspace", workspace]);
  assert.equal(result.status, 0, result.stderr);
  const summary = JSON.parse(result.stdout);
  assert.equal(summary.fileCount, 1);
  assert.deepEqual(summary.blueprints, ["blueprint/blueprint.json"]);
  assert.equal(summary.untrusted, true);
  assert.equal(result.stderr, "");
});

test("serve reserves stdout for JSON-RPC, including in offline mode", t => {
  const { workspace, sessions } = fixture(t);
  const input = [
    { jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: 1 } },
    { jsonrpc: "2.0", id: 2, method: "shutdown" },
  ].map(item => JSON.stringify(item) + "\n").join("");
  for (const config of [[], loopback]) {
    const result = cli(["serve", "--workspace", workspace, "--sessions", sessions, ...config], input);
    assert.equal(result.status, 0, result.stderr);
    const replies = result.stdout.trim().split("\n").map(line => JSON.parse(line));
    assert.deepEqual(replies.map(reply => reply.id), [1, 2]);
    assert.equal(replies[0].result.protocolVersion, 1);
    assert.equal(replies[1].result, null);
    assert.equal(result.stderr, "");
  }
});

function confirm(label: string): string {
  const match = /Type (yes [a-f0-9]{8}) to approve/.exec(label);
  assert.ok(match);
  return match[1];
}

function scripted(answers: string[]) {
  return async (label: string) => {
    const answer = answers.shift() ?? "/exit";
    return answer === "<confirm>" ? confirm(label) : answer;
  };
}

test("TTY /exit pauses input and lets the event loop process the pause before close", async () => {
  const input = new PassThrough();
  const lines = createInterface({ input, output: new PassThrough(), terminal: true, historySize: 0 });
  const answer = terminalQuestion(lines)("You> ", new AbortController().signal);
  input.write("/exit\r");
  assert.equal(await answer, "/exit");

  const events: string[] = [];
  lines.once("pause", () => {
    events.push("pause");
    setImmediate(() => events.push("pause processed"));
  });
  lines.once("close", () => events.push("close"));
  const closing = closeTerminal(lines);
  assert.deepEqual(events, ["pause"]);
  await closing;
  assert.deepEqual(events, ["pause", "pause processed", "close"]);
});

test("TTY Enter discards type-ahead, including a partial line with a moved cursor", async t => {
  const input = new PassThrough();
  const lines = createInterface({ input, output: new PassThrough(), terminal: true, historySize: 0 });
  t.after(() => lines.close());
  const question = terminalQuestion(lines);
  const session = { sessionId: "fixture", workspaceChanged: false, history: [] };
  const decisions: boolean[] = [];
  const printed: string[] = [];
  const expiresAt = Date.now() + 60_000;
  const answers = ["", "", "yes", "yes 44444444", "yes 44444444"];
  let resolveDecision: () => void;
  await conversation({
    create: async () => session, resume: async () => session, close: async () => {},
    decide({ approved }) {
      decisions.push(approved);
      resolveDecision();
      return true;
    },
    async prompt({ emit }) {
      const id = String(decisions.length + 1);
      const waiting = new Promise<void>(resolve => { resolveDecision = resolve; });
      if (id === "1") {
        input.write("yes");
        assert.equal(lines.line, "yes");
      }
      if (id === "2") {
        input.write("yes 22222222\x1b[D");
        assert.equal(lines.line, "yes 22222222");
        assert.equal(lines.cursor, lines.line.length - 1);
      }
      emit({
        type: "approval.required", kind: "remote", approvalId: id, digest: id.repeat(64),
        provider: "fixture", endpoint: "http://127.0.0.1", model: "fixture", mode: "plan", expiresAt,
        scope: { contextTruncated: id === "1", pathsIncomplete: id === "2", omittedTools: id === "3" ? 1 : 0 },
      });
      await waiting;
      return { text: "ok", requests: 0, steps: 0,
        usage: { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0 } };
    },
  }, undefined, async (label, signal) => {
    const answer = question(label, signal);
    assert.equal(lines.line, "");
    const task = label.startsWith("You ");
    if (!task) assert.equal(confirm(label), "yes " + String(decisions.length + 1).repeat(8));
    const text = task ? (answers.length ? "next" : "/exit") : answers.shift();
    input.write(text + "\r");
    return answer;
  }, line => printed.push(line), new AbortController().signal);
  assert.deepEqual(decisions, [false, false, false, true, false]);
  assert.equal(printed.filter(line => line.startsWith("WARNING: Incomplete scope")).length, 3);
  const outbound = printed.find(line => line.startsWith("Outbound request "))!;
  const metadata = JSON.parse(outbound.slice("Outbound request ".length));
  assert.equal(metadata.mode, "plan");
  assert.equal(metadata.expiresAt, expiresAt);
  assert.equal(metadata.scope.contextTruncated, true);
});

test("a second request in the same turn requires a fresh approval and can be declined", async t => {
  const config = fixture(t);
  let calls = 0;
  const host = new BlueprintHost({ ...config, client: {
    remote: true, provider: "fixture", endpoint: "http://127.0.0.1/chat", model: "local",
    async complete() {
      calls++;
      return { content: "", reasoning: synthetic, toolCalls: [{ id: "A", name: "inspect_project", arguments: {} }] };
    },
  } });
  t.after(() => host.dispose());
  const answers = ["inspect", "<confirm>", "", "/exit"];
  const lines: string[] = [];
  await conversation(host, undefined, scripted(answers),
    line => lines.push(line), new AbortController().signal);
  assert.equal(calls, 1);
  assert.equal(answers.length, 0);
  const approvals = lines.filter(line => line.startsWith("Outbound request "));
  assert.equal(approvals.length, 2);
  assert.match(approvals[1], /"mode":"plan"/);
  assert.match(approvals[1], /"expiresAt":\d+/);
  assert.match(approvals[1], /"includesReasoning":true/);
  assert.match(approvals[1], /"tool":"inspect_project"/);
  assert.doesNotMatch(lines.join(""), new RegExp(synthetic));
  assert.equal(lines.at(-1), "Request declined.");
});

test("prompt resumes a session, escapes terminal controls and discards approval after cancellation", async t => {
  const config = fixture(t);
  let calls = 0;
  const host = new BlueprintHost({ ...config, client: {
    remote: true, provider: "fixture", endpoint: "http://127.0.0.1/chat", model: "local",
    async complete() {
      calls++;
      const content = calls === 1 ? "ordinary reply" : "Answer\n\x1b[2J\u202e";
      return { content, reasoning: synthetic, actualModel: "fixture-version" };
    },
  } });
  t.after(() => host.dispose());

  const answers = ["first", "<confirm>", "second", "<confirm>", "/exit"];
  const lines: string[] = [];
  await conversation(host, undefined, scripted(answers),
    line => lines.push(line), new AbortController().signal);
  const id = JSON.parse(lines[0]).sessionId;
  assert.equal(calls, 2);
  const response = lines.at(-1)!;
  assert.match(response, /fixture-version/);
  assert.match(response, /"estimated":true/);
  assert.doesNotMatch(response, /[\n\x1b\u202e]/u);
  assert.doesNotMatch(lines.join(""), new RegExp(synthetic));

  const stop = new AbortController();
  let questions = 0;
  await conversation(host, id, async label => {
    if (++questions === 1) return "third";
    stop.abort();
    return confirm(label);
  }, line => lines.push(line), stop.signal);
  assert.equal(questions, 2);
  assert.equal(calls, 2);
  assert.match(lines.at(-1)!, /"assistant":1/);
  assert.deepEqual((await host.resume(id)).history, [{ user: "first", assistant: "ordinary reply" }]);
});
