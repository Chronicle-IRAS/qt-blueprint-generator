import childProcess from "node:child_process";
import { copyFileSync, linkSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Readable, Writable } from "node:stream";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { context } from "./qbg-core.js";
import { run } from "./qbg.js";
import { serveMcp } from "./qbg-mcp.js";
import type { Run } from "./qbg-mcp-tools.js";

vi.setConfig({ testTimeout: 60_000 });

let root: string;
beforeEach(() => { root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg-mcp-"))); });
afterEach(() => { vi.restoreAllMocks(); rmSync(root, { recursive: true, force: true }); });

const meta = {
  "io.modelcontextprotocol/protocolVersion": "2026-07-28",
  "io.modelcontextprotocol/clientCapabilities": {},
};
const frame = (id: string | number | undefined, method: string, params?: object) =>
  JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\r\n";
const call = (id: number, name: string, args?: object) => frame(id, "tools/call", { name, arguments: args, _meta: meta });
const ok = { ok: true, command: "test", exitCode: 0, data: null, diagnostics: [] };

async function exchange(messages: string | Buffer[], run: Run = async () => ok) {
  const input = Readable.from(typeof messages === "string" ? [Buffer.from(messages)] : messages);
  const output: Buffer[] = [];
  await serveMcp(run, root, input, new Writable({
    write(chunk, _, done) { output.push(chunk); done(); },
  }));
  const bytes = Buffer.concat(output).toString("utf8");
  expect(bytes.endsWith("\n")).toBe(true);
  return bytes.trimEnd().split("\n").map(line => {
    const response = JSON.parse(line);
    for (const item of Array.isArray(response) ? response : [response]) expect(item.jsonrpc).toBe("2.0");
    return response;
  });
}

it.each(["2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25", "unknown"])(
  "negotiates the %s initialization handshake, skips notifications and serves tools", async protocolVersion => {
    const [ready, pong, listed, result, unknown, bad] = await exchange(
      frame(0, "initialize", { protocolVersion, capabilities: {}, clientInfo: { name: "test", version: "1" } }) +
      frame(undefined, "notifications/initialized") + frame("alive", "ping") + frame(2, "tools/list") +
      frame(3, "tools/call", { name: "plugins" }) + frame(4, "nonexistent") +
      frame(5, "tools/call", { name: "plugins", arguments: [] }));
    expect(ready).toMatchObject({ id: 0, result: { protocolVersion: protocolVersion === "unknown" ? "2025-11-25" : protocolVersion,
      capabilities: { tools: {} }, serverInfo: { name: "qbg" } } });
    expect(pong).toEqual({ jsonrpc: "2.0", id: "alive", result: {} });
    expect(listed.result.tools.map((t: { name: string }) => t.name))
      .toEqual(["inspect", "plugins", "topology", "validate", "apply", "compile", "suggest", "init"]);
    expect(result.result).toMatchObject({ structuredContent: ok, isError: false, content: [{ type: "text", text: JSON.stringify(ok) }] });
    expect(unknown.error.code).toBe(-32601);
    expect(bad.error.code).toBe(-32602);
  });

it("serves stateless discovery and rejects missing or unsupported per-request versions", async () => {
  const [list, discover, missing, future, bad, response] = await exchange(
    frame(1, "tools/list", { _meta: meta }) + frame(2, "server/discover", { _meta: meta }) +
    frame(3, "tools/list") + frame(4, "tools/list", { _meta: { ...meta, "io.modelcontextprotocol/protocolVersion": "other" } }) +
    call(5, "unknown") + call(6, "plugins"));
  expect(list.result).toMatchObject({ resultType: "complete", cacheScope: "private", ttlMs: expect.any(Number) });
  expect(discover.result).toMatchObject({ resultType: "complete", supportedVersions: expect.arrayContaining(["2026-07-28"]),
    capabilities: { tools: {} }, _meta: { "io.modelcontextprotocol/serverInfo": { name: "qbg" } } });
  expect(missing.error.code).toBe(-32602);
  expect(future.error).toMatchObject({ code: -32022, data: { requested: "other", supported: discover.result.supportedVersions } });
  expect(bad.error.code).toBe(-32602);
  expect(response.result).toMatchObject({ resultType: "complete", isError: false, structuredContent: ok });
});

it("forwards lossless operation text, not parsed and reserialized numbers, and defaults to preview", async () => {
  const file = "演示/blueprint/blueprint.json";
  const full = join(root, file);
  const expectedSha256 = "b".repeat(64);
  const ops = '[ { "kind":"node-property", "value":900719925474099312345 } ]';
  const seen: [string[], string | undefined][] = [];
  const input = Buffer.from(call(1, "apply", { file, expectedSha256, ops: [] }).replace('"ops":[]', '"ops":' + ops)
    + call(2, "compile", { file }) + call(3, "compile", { file, output: "out", dryRun: false })
    + call(4, "suggest", { file, prompt: "--output", mode: "draft" })
    + call(5, "inspect", { dir: ".", offset: 8 }));
  const split = input.indexOf("演") + 1;
  const replies = await exchange([input.subarray(0, split), input.subarray(split)], async (args, stdin) => {
    seen.push([args, stdin]);
    return ok;
  });
  expect(replies.map(r => r.result.isError)).toEqual([false, false, false, false, false]);
  expect(seen).toEqual([
    [["apply", full, "--ops", "-", "--dry-run", "--expect-sha256", expectedSha256], ops],
    [["compile", full, "--output", join(root, "演示", "generated"), "--dry-run"], undefined],
    [["compile", full, "--output", join(root, "out")], undefined],
    [["suggest", full, "--prompt=--output", "--mode", "draft"], undefined],
    [["project", "inspect", root, "--offset", "8"], undefined],
  ]);
});

it("reports standalone compile diagnostics before asking for an output directory", async () => {
  const fixtures = new URL("../../tests/fixtures/blueprint-v2/", import.meta.url);
  const samples = ["invalid/port-direction-enum", "semantic-only/dangling-endpoint", "valid/empty-structural-document"];
  samples.forEach((sample, index) => copyFileSync(new URL(sample + ".json", fixtures), join(root, index + ".json")));
  const replies = await exchange([0, 1, 2, 3].map(id =>
    call(id, "compile", { file: id + ".json", dryRun: false })).join(""), run);
  expect(replies.map(r => r.result.structuredContent.exitCode)).toEqual([4, 5, 7, 3]);
  expect(replies[0].result.structuredContent.diagnostics[0].path).toBe("/nodes/0/ports/0/direction");
});

it("never authorizes writes when no output path can be checked", async () => {
  const calls: string[][] = [];
  const [result] = await exchange(call(0, "compile", { file: "standalone.json", dryRun: false }),
    async args => { calls.push(args); return ok; });
  expect(calls).toEqual([["compile", join(root, "standalone.json"), "--dry-run"]]);
  expect(result.result.structuredContent.exitCode).toBe(2);
});

it("looks up leading-dash plugin IDs literally without changing the pinned registry", async () => {
  const declaration = new URL("../../examples/blueprint-v2-readonly/trusted-declarations.json", import.meta.url);
  const trust = join(root, "catalog.json");
  writeFileSync(trust, readFileSync(declaration, "utf8").replaceAll("org.example.pipeline", "-local"));
  const selected = await context(trust);
  const [list, local, help, override] = await exchange(
    call(1, "plugins") + call(2, "plugins", { pluginId: "-local" }) +
    call(3, "plugins", { pluginId: "--help" }) + call(4, "plugins", { pluginId: "--trust" }),
    args => run(args, undefined, selected));
  expect(list.result.structuredContent.data.plugins).toContainEqual(expect.objectContaining({ pluginId: "-local" }));
  expect(local.result.structuredContent.data).toMatchObject({ pluginId: "-local", trust });
  for (const reply of [help, override]) {
    expect(reply.result.structuredContent).toMatchObject({
      command: "plugins describe", exitCode: 2, error: { code: "PLUGIN_NOT_FOUND" },
    });
  }
});

it("rejects out-of-root, linked, malformed and undeclared inputs without invoking the runner", async () => {
  const dir = join(root, "test");
  mkdirSync(dir);
  symlinkSync(dir, join(root, "link"), process.platform === "win32" ? "junction" : "dir");
  writeFileSync(join(dir, "x.json"), "{}");
  linkSync(join(dir, "x.json"), join(root, "alias.json"));
  const ops = [{ kind: "project-name", value: "abc" }];
  let count = 0;
  const replies = await exchange(
    call(1, "inspect", { dir: "../outside" }) + call(2, "validate", { file: "link/x.json" }) +
    call(3, "topology", { file: "alias.json" }) + call(4, "apply", { file: "x.json", ops, dryRun: "false" }) +
    call(5, "plugins", { pluginId: "bad/id" }) + call(6, "plugins", { trust: "unchecked.json" }) +
    call(7, "compile", { file: "x.json", output: "../outside", dryRun: false }) +
    call(8, "init", { dir: "new" }) + call(9, "apply", { file: "x.json", ops: "../outside" }) +
    call(10, "validate", { file: "x.json", offset: -1 }) + call(11, "inspect", { dir: "\\\\host\\share" }),
    async () => { count++; return ok; });
  expect(count).toBe(0);
  expect(replies.map(r => r.result.structuredContent.exitCode)).toEqual([3, 3, 3, 2, 2, 2, 3, 2, 2, 2, 3]);
  expect(replies.every(r => r.result.isError)).toBe(true);
});

it.runIf(process.platform === "win32")("fails closed when native Windows attribute checks mark or cannot inspect the server root", async () => {
  let invoked = 0;
  const spy = vi.spyOn(childProcess, "execFile").mockImplementationOnce(((...args: any[]) => {
    queueMicrotask(() => args.at(-1)(new Error("PowerShell unavailable"), "", ""));
    return { stdin: { on() { return this; }, end() {} } } as any;
  }) as any).mockImplementation(((...args: any[]) => ({
    stdin: { on() { return this; }, end(data: string) {
      args.at(-1)(null, JSON.stringify(JSON.parse(data).map(() => 0x400)), "");
    } },
  })) as any);
  const replies = await exchange(call(1, "inspect", { dir: "." }) + call(2, "validate", { file: "x.json" }),
    async () => { invoked++; return ok; });
  expect(invoked).toBe(0);
  expect(replies.map(r => r.result.structuredContent)).toMatchObject([
    { ok: false, exitCode: 3, error: { code: "MCP_UNSAFE_PATH" } },
    { ok: false, exitCode: 3, error: { code: "MCP_UNSAFE_PATH" } },
  ]);
  expect(spy).toHaveBeenCalledTimes(2);
});

it("recovers from malformed UTF-8, duplicate fields and oversized input across chunk boundaries", async () => {
  const responses = await exchange([
    Buffer.from([0xff, 10]), Buffer.from('{"jsonrpc":"2.0","id":1,"id":2,"method":"ping"}\n'),
    Buffer.alloc(8 * 1024 * 1024, 65), Buffer.from("x\n" + frame(3, "ping")),
  ]);
  expect(responses.slice(0, 3).map(r => r.error.code)).toEqual([-32700, -32600, -32600]);
  for (const reply of responses.slice(0, 3)) expect(reply).not.toHaveProperty("id");
  expect(responses[3]).toMatchObject({ id: 3, result: {} });
});

it("preserves an identified request with ID zero on a tool error", async () => {
  const [reply] = await exchange(call(0, "unknown"));
  expect(reply).toMatchObject({ id: 0, error: { code: -32602 } });
});

it("cancels queued writes without dropping unrelated requests", async () => {
  const seen: string[] = [];
  const responses = await exchange(call(1, "plugins") + call(2, "init", { dir: "new", confirm: true }) +
    frame(undefined, "notifications/cancelled", { requestId: 2 }) + call(3, "plugins"),
    async args => {
      seen.push(args[0]);
      await new Promise<void>(done => setImmediate(done));
      return ok;
    });
  expect(seen).toEqual(["plugins", "plugins"]);
  expect(responses.map(r => r.id)).toEqual([1, 3]);
});

it("accepts request batches only for the 2025-03-26 revision, never a batched initialize", async () => {
  const batch = JSON.stringify([
    { jsonrpc: "2.0", id: 1, method: "ping" },
    { jsonrpc: "2.0", method: "notifications/initialized" },
    { jsonrpc: "2.0", id: 2, method: "tools/call", params: { name: "plugins" } },
    { jsonrpc: "2.0", id: 3, method: "initialize" },
  ]) + "\n";
  const [, replies] = await exchange(frame(0, "initialize", { protocolVersion: "2025-03-26",
    capabilities: {}, clientInfo: { name: "test", version: "1" } }) + batch);
  expect(replies).toMatchObject([{ id: 1, result: {} }, { id: 2, result: { isError: false } },
    { error: { code: -32600 } }]);
  expect((await exchange(batch))[0].error.code).toBe(-32600);
});
