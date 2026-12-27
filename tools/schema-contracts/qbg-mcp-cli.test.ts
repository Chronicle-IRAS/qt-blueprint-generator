import { spawnSync } from "node:child_process";
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it } from "vitest";
import { qbgBin, runQbg } from "./qbg-test-utils.js";

it("distinguishes a literal --json plugin ID from the output option", () => {
  const root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg literal ")));
  try {
    const example = new URL("../../examples/blueprint-v2-readonly/trusted-declarations.json", import.meta.url);
    const trust = join(root, "catalog.json");
    writeFileSync(trust, readFileSync(example, "utf8").replaceAll("org.example.pipeline", "--json"));
    const describe = (...options: string[]) => {
      const reply = spawnSync(process.execPath, [qbgBin, "plugins", "describe", "--trust", trust,
        ...options, "--", "--json"], { encoding: "utf8", timeout: 20_000, windowsHide: true });
      expect(reply.status, reply.stderr).toBe(0);
      expect(reply.stderr).toBe("");
      return JSON.parse(reply.stdout);
    };
    const plain = describe();
    expect(plain).toMatchObject({ pluginId: "--json" });
    expect(describe("--json")).toMatchObject({ ok: true, command: "plugins describe", data: plain });
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
}, 45_000);

it("provides the same standalone guide in human-readable and JSON mode", async () => {
  const plain = spawnSync(process.execPath, [qbgBin, "guide"], { encoding: "utf8", timeout: 20_000, windowsHide: true });
  expect(plain.status, plain.stderr).toBe(0);
  expect(plain.stderr).toBe("");
  const { status, json, stderr } = await runQbg(["guide"]);
  expect(status, stderr).toBe(0);
  expect(stderr).toBe("");
  expect(json).toMatchObject({ ok: true, command: "guide", exitCode: 0, data: { text: plain.stdout.trimEnd() } });
  for (const term of ["project inspect", "plugins describe", "topology", "suggest", "apply", "--dry-run",
    "--expect-sha256", "validate", "compile", "mcp --root", "dryRun=false", "confirm=true", "7 compilation"]) {
    expect(json.data.text).toContain(term);
  }
}, 45_000);

it("runs all eight MCP tools over real stdio with no extra stdout and no implicit writes", () => {
  const root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg mcp 蓝图 ")));
  try {
    // The fixture trust file is operator-selected at launch. No tool can
    // replace it with a declaration supplied by the blueprint.
    const base = new URL("../../tests/fixtures/p2b-qt-generation/", import.meta.url);
    mkdirSync(join(root, "sample/blueprint"), { recursive: true });
    const file = "sample/blueprint/blueprint.json";
    const trust = join(root, "trust.json");
    copyFileSync(new URL("blueprint.json", base), join(root, file));
    copyFileSync(new URL("trust.json", base), trust);
    const ops = [{ kind: "project-name", value: "renamed" }];
    const call = (id: number, name: string, args: object) =>
      ({ id, method: "tools/call", params: { name, arguments: args } });
    const lines = [
      { id: 0, method: "initialize", params: { protocolVersion: "2025-11-25", capabilities: {},
        clientInfo: { name: "qbg-test", version: "1" } } },
      { method: "notifications/initialized" },
      call(1, "plugins", { pluginId: "org.blueprint.qt" }),
      call(2, "validate", { file }),
      call(3, "topology", { file }),
      call(4, "compile", { file }),
      call(5, "apply", { file, ops }),
      call(6, "inspect", { dir: "sample" }),
      call(7, "apply", { file, ops, dryRun: false }),
      call(8, "inspect", { dir: "sample" }),
      call(9, "apply", { file, ops, dryRun: false, expectedSha256: "0".repeat(64) }),
      call(10, "init", { dir: "new", name: "new project", confirm: true }),
      call(11, "suggest", { file: "new/blueprint/blueprint.json", prompt: "计数器" }),
    ];
    const input = lines.map(msg => JSON.stringify({ jsonrpc: "2.0", ...msg })).join("\n") + "\n";
    const child = spawnSync(process.execPath, [qbgBin, "mcp", "--root", root, "--trust", trust],
      { input, windowsHide: true, encoding: "utf8", timeout: 60_000, maxBuffer: 8 * 1024 * 1024 });
    expect(child.status, child.error?.message ?? child.stderr).toBe(0);
    const responses = child.stdout.trimEnd().split("\n").map(line => JSON.parse(line));
    expect(responses.map(r => r.id)).toEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11]);
    for (const reply of responses.slice(1)) {
      const result = reply.result;
      expect(result, JSON.stringify(reply.error)).toBeDefined();
      expect(result.isError, result.content[0].text).toBe(reply.id === 9);
      expect(JSON.parse(result.content[0].text)).toEqual(result.structuredContent);
    }
    const body = (id: number) => responses[id].result.structuredContent;
    expect(body(1).data.nodeDefinitions.length).toBeGreaterThan(0);
    expect(body(4).data).toMatchObject({ dryRun: true, output: join(root, "sample/generated") });
    expect(existsSync(join(root, "sample/generated"))).toBe(false);
    expect(body(5).data.writeState).toBe("not-written");
    expect(body(6).data.projectName).toBe("P2B Qt Runtime");
    expect(body(7).data.writeState).toBe("verified");
    expect(body(8).data.projectName).toBe("renamed");
    expect(body(9)).toMatchObject({ exitCode: 6, error: { code: "CONFLICT" } });
    expect(JSON.parse(readFileSync(join(root, file), "utf8")).projectName).toBe("renamed");
    expect(body(11).data.ops.length).toBeGreaterThan(0);
    expect(JSON.parse(readFileSync(join(root, "new/blueprint/blueprint.json"), "utf8")).nodes).toEqual([]);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
}, 70_000);

it("uses bundled trust by default, keeps exact input numbers and will not partially apply a lossy batch", () => {
  const root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg-mcp-default-")));
  try {
    const file = "new/blueprint/blueprint.json";
    const call = (id: number, name: string, args: object) => JSON.stringify({
      jsonrpc: "2.0", id, method: "tools/call", params: { name, arguments: args, _meta: {
        "io.modelcontextprotocol/protocolVersion": "2026-07-28", "io.modelcontextprotocol/clientCapabilities": {},
      } },
    });
    const change = { kind: "project-name", value: "final name" };
    const inaccurate = (id: number, decimal: string) =>
      call(id, "apply", { file, dryRun: false, ops: [
        { kind: "project-name", value: "must not persist" },
        { kind: "node-property", nodeId: "missing", property: "value", value: "DECIMAL" },
      ] }).replace('"DECIMAL"', decimal);
    const input = [
      call(1, "init", { dir: "new", confirm: true }),
      call(2, "apply", { file, ops: [change], dryRun: false }),
      inaccurate(3, "900719925474099312345"),
      inaccurate(4, "1.000000000000000000001"),
      call(5, "inspect", { dir: "new" }),
    ].join("\n") + "\n";
    const child = spawnSync(process.execPath, [qbgBin, "mcp"],
      { cwd: root, input, windowsHide: true, encoding: "utf8", timeout: 60_000 });
    expect(child.status, child.error?.message ?? child.stderr).toBe(0);
    const replies = child.stdout.trimEnd().split("\n").map(line => JSON.parse(line).result);
    expect(replies.map(reply => reply.isError)).toEqual([false, false, true, true, false]);
    expect(replies[1].structuredContent.data.writeState).toBe("verified");
    for (const reply of replies.slice(2, 4)) {
      expect(reply.structuredContent).toMatchObject({ exitCode: 2, error: { code: "INVALID_EDIT" } });
      expect(reply.structuredContent.error.message).toMatch(/round-trip/);
    }
    expect(replies[4].structuredContent.data).toMatchObject({ projectName: "final name", trust: "builtin" });
    expect(JSON.parse(readFileSync(join(root, file), "utf8")).projectName).toBe("final name");
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
}, 70_000);
