import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { expect, it } from "vitest";
import { compileNodePropertiesSchema } from "./plugin-descriptors.js";
import { PluginRegistry } from "./plugin-registry.js";
import { QbgError } from "./qbg-core.js";
import { scaffold } from "./qbg-plugin-scaffold.js";

const demo = { id: "org.example.demo", name: "Demo", version: "1.0.0", type: "node" };

it("keeps the checked-in example byte-for-byte reproducible", () => {
  for (const [name, text] of Object.entries(scaffold(demo))) {
    const file = new URL("../../examples/qbg-plugin-demo/" + name, import.meta.url);
    expect(readFileSync(file, "utf8"), name).toBe(text);
  }
});

it("creates a reproducible self-contained descriptor with working positive and negative cases", () => {
  const files = scaffold(demo);
  expect(scaffold(demo)).toEqual(files);
  expect(Object.keys(files).sort()).toEqual(["README.md", "plugin.json", "tests.json"]);
  for (const body of Object.values(files)) {
    expect(body).not.toMatch(/^\uFEFF|\r/);
    expect(body.endsWith("\n")).toBe(true);
  }
  const descriptor = JSON.parse(files["plugin.json"]);
  const sha256 = createHash("sha256").update(files["plugin.json"]).digest("hex");
  const registry = new PluginRegistry();
  const lock = { pluginId: demo.id, package: demo.id, version: demo.version, pluginApiVersion: "1.0-draft", sha256 };
  expect(registry.register([descriptor], [lock]).diagnostics).toEqual([]);
  expect(descriptor.manifest.dependencies).toEqual([]);
  expect(files["plugin.json"]).not.toContain("trustedLocks");
  const typeId = demo.id + "/echo";
  const targetId = demo.id + "/application";
  const node = registry.getNode(typeId, demo.version)!.declaration;
  expect(node.title).toBe(demo.name);
  expect(node.supportedTargets).toEqual([targetId]);
  expect(registry.getTarget(targetId)?.declaration.supportedNodeDefinitions)
    .toEqual([{ typeId, nodeDefinitionVersion: demo.version }]);
  expect(registry.getType(demo.id + "/text")?.pluginId).toBe(demo.id);
  expect(node.ports).toEqual([
    { id: "in", name: "Input", direction: "in", kind: "data", typeId: demo.id + "/text" },
    { id: "out", name: "Output", direction: "out", kind: "data", typeId: demo.id + "/text" },
  ]);
  const { cases } = JSON.parse(files["tests.json"]);
  expect(cases).toEqual([
    { typeId, nodeDefinitionVersion: demo.version, properties: { label: "Hello" }, ports: node.ports, expect: "pass" },
    { typeId, nodeDefinitionVersion: demo.version, properties: { label: 42 }, expect: "fail" },
  ]);
  const accepts = compileNodePropertiesSchema(node.propertiesSchema);
  expect(accepts(cases[0].properties)).toBe(true);
  expect(accepts(cases[1].properties)).toBe(false);
  expect(accepts({})).toBe(false);
  expect(accepts({ label: "" })).toBe(false);
  expect(accepts({ label: "Hello", extra: true })).toBe(false);
  expect(files["README.md"]).toContain("qbg plugins test ./demo --json");
  expect(files["README.md"]).toContain("qbg plugins pack ./demo --out ./dist --dry-run --json");
});

it("preserves display text as JSON data and keeps it out of Markdown and shell commands", () => {
  const name = '温度 "输入" </title> <img src=x> $(echo test) ' + String.fromCharCode(96);
  const version = "2.0.0-beta.1+build.003";
  const files = scaffold({ ...demo, id: "sensor-hub.v2_demo", name, version });
  const descriptor = JSON.parse(files["plugin.json"]);
  expect(descriptor.nodeDefinitions[0]).toMatchObject({ title: name, nodeDefinitionVersion: version });
  expect(descriptor.manifest).toMatchObject({ pluginId: "sensor-hub.v2_demo", version });
  expect(files["README.md"]).not.toMatch(/<img|echo test/);
  expect(JSON.parse(scaffold({ ...demo, id: "demo" })["plugin.json"]).manifest.pluginId).toBe("demo");
});

it("rejects invalid template options before producing any files", () => {
  const inputs = [
    ...["", "/id", ".bad", "bad..id", "demo.", "two words", "a/b", "a\\b", "../a", "@org", "x\n", "x$y"]
      .map(id => ({ id })),
    ...["", "1", "1.2", "01.0.0", "1.2.3-", "1.2.3-pre.01", "1.2.3+", "1.2.3/build", "1.2.3\n"]
      .map(version => ({ version })),
    ...["", "   ", "Line\nbreak", "Colour\u001b[0m", "broken\ud800"].map(name => ({ name })),
    { type: "bridge" }, { type: "script" },
  ];
  for (const options of inputs) {
    expect(() => scaffold({ ...demo, ...options }), JSON.stringify(options))
      .toThrowError(expect.objectContaining({ exitCode: 2, message: expect.stringContaining("--") }));
    expect(() => scaffold({ ...demo, ...options })).toThrow(QbgError);
  }
});
