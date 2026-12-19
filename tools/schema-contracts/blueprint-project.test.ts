import fs from "node:fs/promises";
import { readFileSync } from "node:fs";
import { createHash } from "node:crypto";
import os from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { PluginRegistry } from "./plugin-registry.js";
import {
  catalog,
  create,
  createProject,
  handleBlueprintProjectRequest,
  saveAs,
} from "./blueprint-project.js";

vi.setConfig({ testTimeout: 30000 });

const roots: string[] = [];
afterEach(async () => {
  for (const root of roots.splice(0)) await fs.rm(root, { recursive: true, force: true });
});

async function emptyDirectory(): Promise<string> {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "blueprint-project-"));
  roots.push(root);
  return root;
}

const loadFixture = (relative: string): unknown =>
  JSON.parse(readFileSync(new URL(relative, import.meta.url), "utf8"));
const readText = (relative: string): string =>
  readFileSync(new URL(relative, import.meta.url), "utf8");

const descriptorsFixture = (): unknown =>
  loadFixture("../../tests/fixtures/plugin-descriptors/descriptors.json");
const pinsFixture = (): unknown => [
  { pluginId: "org.example.pipeline", package: "pipeline-plugin", version: "1.2.0", sha256: "a".repeat(64), pluginApiVersion: "1.0-draft" },
  { pluginId: "org.example.math", package: "math-plugin", version: "2.0.0", sha256: "b".repeat(64), pluginApiVersion: "1.0-draft" },
];
const p2bBundle = (): { descriptors: unknown; trustedLocks: unknown } =>
  loadFixture("../../tests/fixtures/p2b-qt-generation/trust.json") as { descriptors: unknown; trustedLocks: unknown };
const p2bRegistry = (): PluginRegistry => {
  const registry = new PluginRegistry();
  const bundle = p2bBundle();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  return registry;
};
const fixtureRegistry = (): PluginRegistry => {
  const registry = new PluginRegistry();
  expect(registry.register(descriptorsFixture(), pinsFixture()).diagnostics).toEqual([]);
  return registry;
};
const sha256 = (value: string | Buffer) => createHash("sha256").update(value).digest("hex");
const request = (operation: string, payload: object = {}, registry: unknown = p2bBundle()) =>
  handleBlueprintProjectRequest({ protocolVersion: 2, requestId: "project-1", operation, registry, ...payload });

it("lists only trusted static targets and node definitions without touching documents", () => {
  const registry = fixtureRegistry();
  expect(catalog(registry)).toEqual({
    status: "catalog",
    targets: [{ targetId: "org.example.pipeline/application", pluginId: "org.example.pipeline" }],
    nodes: [
      {
        typeId: "org.example.math/consumer", displayName: "Value consumer", category: "org.example.math",
        pluginId: "org.example.math", supportedTargets: ["org.example.pipeline/application"],
      },
      {
        typeId: "org.example.pipeline/source", displayName: "Reading source", category: "org.example.pipeline",
        pluginId: "org.example.pipeline", supportedTargets: ["org.example.pipeline/application"],
      },
    ],
  });
  const empty = new PluginRegistry();
  expect(catalog(empty)).toEqual({ status: "catalog", targets: [], nodes: [] });
  const p2b = catalog(p2bRegistry());
  expect(p2b.targets).toEqual([{ targetId: "org.blueprint.qt/widgets", pluginId: "org.blueprint.qt" }]);
  expect(p2b.nodes).toHaveLength(4);
  expect(p2b.nodes).toContainEqual({
    typeId: "org.blueprint.qt/start", displayName: "Start", category: "org.blueprint.qt",
    pluginId: "org.blueprint.qt", supportedTargets: ["org.blueprint.qt/widgets"],
  });
  expect(p2b.nodes).toContainEqual({
    typeId: "org.blueprint.qt/ui-page", displayName: "UI Page", category: "org.blueprint.qt",
    pluginId: "org.blueprint.qt", supportedTargets: ["org.blueprint.qt/widgets"],
  });
});

it("omits ambiguous node typeId declarations from the catalog", () => {
  const descriptors = structuredClone(descriptorsFixture()) as any[];
  const source = structuredClone(descriptors[0].nodeDefinitions[0]);
  source.nodeDefinitionVersion = "3.1.0";
  descriptors[0].nodeDefinitions.push(source);
  descriptors[0].targets[0].supportedNodeDefinitions.push({ typeId: source.typeId, nodeDefinitionVersion: source.nodeDefinitionVersion });
  const registry = new PluginRegistry();
  expect(registry.register(descriptors, pinsFixture()).diagnostics).toEqual([]);
  const listed = catalog(registry);
  expect(listed.nodes.map(node => node.typeId)).toEqual(["org.example.math/consumer"]);
});

it("catalog request echoes the protocol envelope and fails closed for invalid declarations", async () => {
  const reply = await request("catalog", {}, { descriptors: descriptorsFixture(), trustedLocks: pinsFixture() });
  expect(reply).toMatchObject({ protocolVersion: 2, requestId: "project-1", operation: "catalog", canGenerate: false });
  expect(reply.result).toMatchObject({ status: "catalog" });
  expect("readResult" in reply).toBe(false);
  const invalid = await request("catalog", {}, { descriptors: descriptorsFixture(), trustedLocks: [] });
  expect(invalid).toMatchObject({
    protocolVersion: 2, operation: "catalog", canGenerate: false,
    result: { status: "failed", code: "REGISTRY_INVALID", writeState: "not-written", canGenerate: false },
  });
  expect(invalid.result).toHaveProperty("diagnostics");
  const malformed = await request("catalog", {}, { descriptors: [] });
  expect(malformed.result).toMatchObject({ status: "failed", code: "PROTOCOL_INVALID" });
});

it("creates a minimal legal empty single-unit project using the independent P2B trust bundle", async () => {
  const directory = await emptyDirectory();
  const reply = await request("create", {
    directory,
    projectId: "fresh-project",
    projectName: "新建 项目",
    targetId: "org.blueprint.qt/widgets",
  });
  expect(reply).toMatchObject({
    protocolVersion: 2, requestId: "project-1", operation: "create", canGenerate: false, writable: true,
    editTargets: { projectName: "新建 项目", nodes: [] },
    result: { status: "loaded", canGenerate: false },
  });
  if (reply.result.status !== "loaded") throw new Error(JSON.stringify(reply));
  const fileBytes = await fs.readFile(path.join(directory, "blueprint.json"));
  expect(await fs.readdir(directory)).toEqual(["blueprint.json"]);
  expect(reply.result.sha256).toBe(sha256(fileBytes));
  expect(reply.result.readResult.sourceText).toBe(fileBytes.toString("utf8"));
  expect(reply.result.readResult.semanticValid).toBe(true);
  expect(reply.result.readResult.diagnostics).toEqual([]);
  expect(reply.readResult).toEqual(reply.result.readResult);
  const document = JSON.parse(fileBytes.toString("utf8"));
  expect(document).toMatchObject({
    schemaVersion: 2,
    projectId: "fresh-project",
    projectName: "新建 项目",
    units: [{ id: "main", targetId: "org.blueprint.qt/widgets", pluginId: "org.blueprint.qt", settings: {} }],
    nodes: [],
    edges: [],
    channels: [],
    driverBindings: [],
    extensions: {},
  });
  expect(document.pluginLocks).toContainEqual({
    pluginId: "org.blueprint.qt", package: "blueprint-qt-target", version: "0.1.0",
    sha256: "a".repeat(64), pluginApiVersion: "1.0-draft",
  });
  expect(document.pluginLocks.map((lock: { pluginId: string }) => lock.pluginId).sort())
    .toEqual(["org.blueprint.core", "org.blueprint.qt"]);
  expect(createProject).toBe(create);

  // A second creation never overwrites the first project.
  const bytesBefore = await fs.readFile(path.join(directory, "blueprint.json"));
  const conflict = await request("create", {
    directory, projectId: "second", projectName: "Second", targetId: "org.blueprint.qt/widgets",
  });
  expect(conflict.result).toMatchObject({ status: "failed", code: "CONFLICT", writeState: "not-written" });
  expect(await fs.readFile(path.join(directory, "blueprint.json"))).toEqual(bytesBefore);
});

it("rejects blank creation fields in both the protocol and direct API without writing", async () => {
  const directory = await emptyDirectory();
  for (const key of ["projectId", "projectName", "targetId", "directory"]) {
    for (const value of ["", " \t "]) {
      const fields = { directory, projectId: "p", projectName: "P", targetId: "org.blueprint.qt/widgets", [key]: value };
      expect((await request("create", fields)).result).toMatchObject({
        status: "failed", code: "PROTOCOL_INVALID", writeState: "not-written",
      });
      expect(await create(fields.directory, fields.projectId, fields.projectName, fields.targetId, p2bRegistry()))
        .toMatchObject({ status: "failed", writeState: "not-written" });
    }
  }
  expect(await fs.readdir(directory)).toEqual([]);
});

it("create rejects unknown targets, invalid fields and unsuitable directories without writing", async () => {
  const directory = await emptyDirectory();
  const unknown = await request("create", {
    directory, projectId: "p", projectName: "P", targetId: "org.blueprint.qt/missing",
  });
  expect(unknown.result).toMatchObject({ status: "failed", code: "TARGET_UNAVAILABLE", writeState: "not-written" });
  expect(await fs.readdir(directory)).toEqual([]);

  for (const [payload, code] of [
    [{ directory: "relative/path", projectId: "p", projectName: "P", targetId: "org.blueprint.qt/widgets" }, "PROTOCOL_INVALID"],
    [{ directory, projectId: "", projectName: "P", targetId: "org.blueprint.qt/widgets" }, "PROTOCOL_INVALID"],
    [{ directory, projectId: "p", projectName: 7, targetId: "org.blueprint.qt/widgets" }, "PROTOCOL_INVALID"],
    [{ directory, projectId: "p", projectName: "P", targetId: "" }, "PROTOCOL_INVALID"],
  ] as const) {
    expect((await request("create", payload)).result).toMatchObject({ status: "failed", code, writeState: "not-written" });
  }
  const direct = await create("relative/path", "p", "P", "org.blueprint.qt/widgets", p2bRegistry());
  expect(direct).toMatchObject({ status: "failed", code: "PATH_UNSAFE", writeState: "not-written" });
  expect(await fs.readdir(directory)).toEqual([]);

  await fs.writeFile(path.join(directory, "keep.txt"), "keep");
  const unsuitable = await request("create", {
    directory, projectId: "p", projectName: "P", targetId: "org.blueprint.qt/widgets",
  });
  expect(unsuitable.result).toMatchObject({ status: "failed", code: "DIRECTORY_UNSUITABLE", writeState: "not-written" });
  expect(await fs.readdir(directory)).toEqual(["keep.txt"]);
  expect(await fs.readFile(path.join(directory, "keep.txt"), "utf8")).toBe("keep");
});

it("create locks the target provider dependency closure for the generic descriptor fixture", async () => {
  const directory = await emptyDirectory();
  const reply = await request("create", {
    directory, projectId: "pipeline-new", projectName: "Pipeline", targetId: "org.example.pipeline/application",
  }, { descriptors: descriptorsFixture(), trustedLocks: pinsFixture() });
  expect(reply).toMatchObject({ operation: "create", writable: true, result: { status: "loaded" } });
  if (reply.result.status !== "loaded") throw new Error(JSON.stringify(reply));
  expect(reply.result.readResult.document.pluginLocks).toEqual([
    { pluginId: "org.example.math", package: "math-plugin", version: "2.0.0", sha256: "b".repeat(64), pluginApiVersion: "1.0-draft" },
    { pluginId: "org.example.pipeline", package: "pipeline-plugin", version: "1.2.0", sha256: "a".repeat(64), pluginApiVersion: "1.0-draft" },
  ]);
  expect(reply.result.readResult.semanticValid).toBe(true);
});

it("seeds every independent validated lock on create", async () => {
  const descriptors = structuredClone(descriptorsFixture()) as any[];
  const pins = structuredClone(pinsFixture()) as any[];
  descriptors.push({
    descriptorVersion: "1.0-draft",
    manifest: {
      manifestVersion: "1.0-draft", pluginId: "org.extra", package: "extra", version: "1.0.0",
      pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2], nodeTypes: [], targets: [],
      capabilities: [], dependencies: [],
    },
    nodeDefinitions: [], types: [], targets: [], bridges: [],
  });
  pins.push({ pluginId: "org.extra", package: "extra", version: "1.0.0", sha256: "c".repeat(64), pluginApiVersion: "1.0-draft" });
  const registry = new PluginRegistry();
  expect(registry.register(descriptors, pins).diagnostics).toEqual([]);
  const directory = await emptyDirectory();
  const result = await create(directory, "all-locks", "All locks", "org.example.pipeline/application", registry);
  if (result.status !== "loaded") throw new Error(JSON.stringify(result));
  const locks = result.readResult.document.pluginLocks as unknown as { pluginId: string }[];
  expect(locks.map(lock => lock.pluginId)).toEqual([
    "org.example.math", "org.example.pipeline", "org.extra",
  ]);
});

it("save-as preserves exact lossless UTF-8 bytes and echoes the load-like reply", async () => {
  const directory = await emptyDirectory();
  const original = readText("../../tests/fixtures/p2b-qt-generation/blueprint.json");
  const sourceText = " \r\n\t" + original.replace(/\r?\n/g, "\r\n") + "\r\n ";
  const reply = await request("save-as", { directory, sourceText });
  expect(reply).toMatchObject({
    protocolVersion: 2, requestId: "project-1", operation: "save-as", canGenerate: false, writable: true,
    editTargets: { projectName: "P2B Qt Runtime" },
    result: { status: "loaded", canGenerate: false, sha256: sha256(Buffer.from(sourceText, "utf8")) },
  });
  if (reply.result.status !== "loaded") throw new Error(JSON.stringify(reply));
  expect(reply.result.readResult.sourceText).toBe(sourceText);
  expect(reply.readResult).toEqual(reply.result.readResult);
  expect(await fs.readdir(directory)).toEqual(["blueprint.json"]);
  expect((await fs.readFile(path.join(directory, "blueprint.json"))).equals(Buffer.from(sourceText, "utf8"))).toBe(true);
  expect(saveAs).toBeTruthy();

  const direct = await saveAs(await emptyDirectory(), sourceText, p2bRegistry());
  expect(direct).toMatchObject({ status: "loaded", sha256: sha256(Buffer.from(sourceText, "utf8")) });
});

it("save-as refuses overwrite, invalid sources, unsafe directories and oversized input", async () => {
  const existing = await emptyDirectory();
  await fs.writeFile(path.join(existing, "blueprint.json"), "unrelated bytes");
  const conflict = await request("save-as", { directory: existing, sourceText: readText("../../tests/fixtures/p2b-qt-generation/blueprint.json") });
  expect(conflict.result).toMatchObject({ status: "failed", code: "CONFLICT", writeState: "not-written" });
  expect(await fs.readFile(path.join(existing, "blueprint.json"), "utf8")).toBe("unrelated bytes");

  const extra = await emptyDirectory();
  await fs.writeFile(path.join(extra, "layout.json"), "keep");
  const unsuitable = await request("save-as", { directory: extra, sourceText: readText("../../tests/fixtures/p2b-qt-generation/blueprint.json") });
  expect(unsuitable.result).toMatchObject({ status: "failed", code: "DIRECTORY_UNSUITABLE", writeState: "not-written" });
  expect(await fs.readdir(extra)).toEqual(["layout.json"]);

  const invalidDir = await emptyDirectory();
  const rejected = await request("save-as", { directory: invalidDir, sourceText: "{" });
  expect(rejected.result).toMatchObject({ status: "failed", code: "SOURCE_REJECTED", writeState: "not-written" });
  expect(rejected.readResult).toMatchObject({ status: "rejected", sourceText: "{" });
  expect(rejected.result).toHaveProperty("readResult", rejected.readResult);
  expect(await fs.readdir(invalidDir)).toEqual([]);

  const bom = await request("save-as", { directory: await emptyDirectory(), sourceText: "﻿" + readText("../../tests/fixtures/p2b-qt-generation/blueprint.json") });
  expect(bom.result).toMatchObject({ status: "failed", code: "ENCODING_INVALID", writeState: "not-written" });

  const relative = await request("save-as", { directory: "relative", sourceText: "{}" });
  expect(relative.result).toMatchObject({ status: "failed", code: "PROTOCOL_INVALID" });

  const tooLarge = await request("save-as", { directory: await emptyDirectory(), sourceText: " ".repeat(8 * 1024 * 1024 + 1) });
  expect(tooLarge.result).toMatchObject({ status: "failed", code: "SOURCE_TOO_LARGE", writeState: "not-written" });
});

it("rejects protocol-invalid envelopes and registry declarations for every operation", async () => {
  for (const input of [
    null, {},
    { protocolVersion: 2, requestId: "", operation: "catalog", registry: p2bBundle() },
    { protocolVersion: 2, requestId: "x", operation: "catalog", registry: {} },
    { protocolVersion: 2, requestId: "x", operation: "unknown", registry: p2bBundle() },
    { protocolVersion: 1, requestId: "x", operation: "catalog", registry: p2bBundle() },
  ]) {
    const reply = await handleBlueprintProjectRequest(input);
    expect(reply.result).toMatchObject({ status: "failed", code: "PROTOCOL_INVALID", writeState: "not-written" });
  }
  const directory = await emptyDirectory();
  for (const [operation, payload] of [
    ["create", { directory, projectId: "p", projectName: "P", targetId: "org.blueprint.qt/widgets" }],
    ["save-as", { directory, sourceText: readText("../../tests/fixtures/p2b-qt-generation/blueprint.json") }],
  ] as const) {
    const reply = await handleBlueprintProjectRequest({
      protocolVersion: 2, requestId: "x", operation, registry: { descriptors: p2bBundle().descriptors, trustedLocks: [] }, ...payload,
    });
    expect(reply).toMatchObject({
      operation, result: { status: "failed", code: "REGISTRY_INVALID", writeState: "not-written" },
    });
  }
  expect(await fs.readdir(directory)).toEqual([]);
});
