import { createHash } from "node:crypto";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it } from "vitest";
import { PluginRegistry } from "./plugin-registry.js";
import { QbgError, type Context } from "./qbg-core.js";
import { checkDescriptor, checkPlugin } from "./qbg-plugin-validation.js";

const file = join("demo", "plugin.json");
const id = "org.example.counter";
const dependency = { pluginId: "org.example.units", version: "1.0.0" };

function example(pluginId = id) {
  const typeId = pluginId + "/count";
  const targetId = pluginId + "/desktop";
  const node = { typeId, nodeDefinitionVersion: "1" };
  return {
    descriptorVersion: "1.0-draft",
    manifest: {
      manifestVersion: "1.0-draft", pluginId, package: pluginId, version: "1.0.0",
      pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2],
      nodeTypes: [typeId], targets: [targetId], capabilities: ["nodes.define", "types.define", "target.lower"],
      dependencies: [] as typeof dependency[],
    },
    nodeDefinitions: [{
      ...node, title: "Count", supportedTargets: [targetId], propertiesSchema: { type: "object" }, portMode: "static",
      ports: [{ id: "n", name: "Count", direction: "out", kind: "data", typeId: pluginId + "/number" }],
    }],
    targets: [{ targetId, supportedNodeDefinitions: [node] }],
    types: [{ typeId: pluginId + "/number", compatibleTo: [] }], bridges: [],
  };
}

function catalog(...descriptors: ReturnType<typeof example>[]): Context {
  const registry = new PluginRegistry();
  const trustedLocks = descriptors.map(d => {
    const { pluginId, package: name, version, pluginApiVersion } = d.manifest;
    return { pluginId, package: name, version, pluginApiVersion,
      sha256: createHash("sha256").update(JSON.stringify(d)).digest("hex") };
  });
  expect(registry.register(descriptors, trustedLocks).diagnostics).toEqual([]);
  return { registry, bundle: { descriptors, trustedLocks }, trust: "operator.json" };
}

function rejected(text: string, code: string, path: string, exitCode = 5, ctx = catalog()) {
  try { checkDescriptor(text, file, ctx); }
  catch (error) {
    expect(error).toBeInstanceOf(QbgError);
    expect(error).toMatchObject({
      exitCode, code,
      diagnostics: expect.arrayContaining([expect.objectContaining({ file, path, code, hint: expect.any(String) })]),
    });
    return;
  }
  throw new Error("Expected rejection: " + code);
}

it("checks the exact UTF-8 bytes in an isolated registry without conferring trust", async () => {
  const ctx = catalog();
  const initial = ctx.registry.snapshot();
  const directory = await mkdtemp(join(tmpdir(), "qbg 插件 "));
  const text = JSON.stringify(example(), null, 2).replaceAll("\n", "\r\n") + "\r\n";
  try {
    const source = join(directory, "plugin.json");
    await expect(checkPlugin(directory, ctx)).rejects.toMatchObject({ exitCode: 3 });
    await writeFile(source, text);
    const plugin = await checkPlugin(directory, ctx);
    expect(plugin).toMatchObject({ directory, file: source, text, trusted: false,
      sha256: createHash("sha256").update(text).digest("hex") });
    expect(plugin.registry.getNode(id + "/count", "1")?.pluginId).toBe(id);
    expect(Object.isFrozen(plugin.descriptor)).toBe(true);
    expect(ctx.registry.snapshot()).toBe(initial);
    expect(ctx.registry.getPlugin(id)).toBeUndefined();
    await writeFile(source, Buffer.from([0xff]));
    await expect(checkPlugin(directory, ctx)).rejects.toMatchObject({ exitCode: 4 });
  } finally { await rm(directory, { recursive: true, force: true }); }
}, 30_000);

it("requires both the pinned bytes and identical declarations to reuse a trusted ID", () => {
  const d = example();
  const ctx = catalog(d);
  const source = JSON.stringify(d);
  const checked = checkDescriptor(source, file, ctx);
  expect(checked.trusted).toBe(true);
  expect(checked.registry).not.toBe(ctx.registry);
  rejected(source + "\n", "DESCRIPTOR_LOCK_MISMATCH", "/manifest/pluginId", 5, ctx);
  d.nodeDefinitions[0].title = "Changed";
  rejected(JSON.stringify(d), "DESCRIPTOR_DUPLICATE", "/manifest/pluginId", 5, ctx);
  expect(ctx.registry.getNode(id + "/count", "1")?.declaration.title).toBe("Count");

  // An operator may have pinned the candidate's bytes next to stale metadata.
  const registry = new PluginRegistry();
  const lock = { ...ctx.registry.getPlugin(id)!.lock, sha256: createHash("sha256").update(JSON.stringify(d)).digest("hex") };
  expect(registry.register([example()], [lock]).diagnostics).toEqual([]);
  rejected(JSON.stringify(d), "DESCRIPTOR_DUPLICATE", "/manifest/pluginId", 5, { ...ctx, registry });
});

it("uses the independent catalog for dependency existence, exact versions and type ownership", () => {
  const d = example();
  d.manifest.dependencies = [dependency];
  d.nodeDefinitions[0].ports[0].typeId = dependency.pluginId + "/number";
  rejected(JSON.stringify(d), "DEPENDENCY_MISSING", "/manifest/dependencies/0/pluginId");
  const ctx = catalog(example(dependency.pluginId));
  expect(checkDescriptor(JSON.stringify(d), file, ctx).trusted).toBe(false);
  d.manifest.dependencies = [{ ...dependency, version: "0.1.0" }];
  rejected(JSON.stringify(d), "DEPENDENCY_VERSION", "/manifest/dependencies/0/version", 5, ctx);
  d.manifest.dependencies = [];
  rejected(JSON.stringify(d), "DEPENDENCY_UNDECLARED", "/nodeDefinitions/0/ports/0/typeId", 5, ctx);
  d.manifest.dependencies = [{ ...dependency, pluginId: id }];
  rejected(JSON.stringify(d), "DEPENDENCY_CYCLE", "/manifest/dependencies");
});

it("distinguishes invalid JSON and structural errors from registry diagnostics", () => {
  rejected('{"name":1,"name":2}', "DUPLICATE_KEY", "", 4);
  rejected("null", "DESCRIPTOR_STRUCTURE", "", 4);
  const d = example();
  rejected(JSON.stringify({ ...d, types: undefined }), "DESCRIPTOR_STRUCTURE", "/types", 4);
  rejected(JSON.stringify({ ...d, manifest: { ...d.manifest, pluginId: "bad/id" } }),
    "DESCRIPTOR_STRUCTURE", "/manifest/pluginId", 4);
  d.manifest.pluginApiVersion = "unsupported";
  rejected(JSON.stringify(d), "DESCRIPTOR_API_UNSUPPORTED", "/manifest/pluginApiVersion");
});

it("retains the registry's ownership, version and properties schema checks", () => {
  const d = example();
  const ctx = catalog(example(dependency.pluginId));
  d.manifest.dependencies = [dependency, dependency];
  rejected(JSON.stringify(d), "DESCRIPTOR_DUPLICATE", "/manifest/dependencies/1/pluginId", 5, ctx);
  d.manifest.dependencies = [];
  d.types[0].typeId = dependency.pluginId + "/foreign";
  rejected(JSON.stringify(d), "DESCRIPTOR_OWNER", "/types/0/typeId");
  d.types[0].typeId = id + "/number";
  d.manifest.supportedBlueprintSchemas = [1];
  rejected(JSON.stringify(d), "DESCRIPTOR_BLUEPRINT_UNSUPPORTED", "/manifest/supportedBlueprintSchemas");
  d.manifest.supportedBlueprintSchemas = [2];
  d.nodeDefinitions[0].propertiesSchema = { type: "unsupported" };
  rejected(JSON.stringify(d), "PROPERTY_SCHEMA_INVALID", "/nodeDefinitions/0/propertiesSchema");
});

it("pinpoints unresolved port types and duplicate IDs inside the source file", () => {
  const d = example();
  const ports = d.nodeDefinitions[0].ports;
  ports.push({ ...ports[0], id: "second", typeId: id + "/missing" });
  rejected(JSON.stringify(d), "DESCRIPTOR_REFERENCE", "/nodeDefinitions/0/ports/1/typeId");
  ports[1].id = "n";
  rejected(JSON.stringify(d), "DESCRIPTOR_DUPLICATE", "/nodeDefinitions/0/ports/1/id");
});

it("reports each unresolved and undeclared port at its own position", () => {
  const d = example();
  const ctx = catalog(example(dependency.pluginId));
  const ports = d.nodeDefinitions[0].ports;
  ports.push(
    { ...ports[0], id: "missing-a", typeId: id + "/absent" },
    { ...ports[0], id: "foreign", typeId: dependency.pluginId + "/number" },
    { ...ports[0], id: "missing-b", typeId: id + "/absent" },
  );
  expect(() => checkDescriptor(JSON.stringify(d), file, ctx)).toThrowError(expect.objectContaining({
    diagnostics: [
      expect.objectContaining({ code: "DESCRIPTOR_REFERENCE", path: "/nodeDefinitions/0/ports/1/typeId" }),
      expect.objectContaining({ code: "DEPENDENCY_UNDECLARED", path: "/nodeDefinitions/0/ports/2/typeId" }),
      expect.objectContaining({ code: "DESCRIPTOR_REFERENCE", path: "/nodeDefinitions/0/ports/3/typeId" }),
    ],
  }));
});
