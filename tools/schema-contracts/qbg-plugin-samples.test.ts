import { join } from "node:path";
import { expect, it } from "vitest";
import { context } from "./qbg-core.js";
import { scaffold } from "./qbg-plugin-scaffold.js";
import { checkSamples } from "./qbg-plugin-samples.js";
import { checkDescriptor } from "./qbg-plugin-validation.js";

const options = { id: "org.example.samples", name: "Samples", type: "node", version: "1.0.0" };
const files = scaffold(options);
const [positive, negative] = JSON.parse(files["tests.json"]).cases;
const suite = (...cases: unknown[]) => JSON.stringify({ cases });
const directory = join(import.meta.dirname, "中文 samples");
const file = join(directory, "tests.json");

// Keep an unrelated catalog available. Looking up an existing external
// declaration must never satisfy a sample for this package.
const catalog = await context(undefined);
const checked = (text: string) => checkDescriptor(text, join(directory, "plugin.json"), catalog);
const plugin = checked(files["plugin.json"]);

function rejects(text: string, exitCode: number, path: string) {
  expect(() => checkSamples(plugin, text)).toThrowError(expect.objectContaining({
    exitCode, diagnostics: [expect.objectContaining({
      file, path, severity: "error", hint: expect.any(String), pluginId: options.id,
    })],
  }));
}

it("checks the generated samples without mutating trust or interpreting script-like data", () => {
  const snapshot = plugin.registry.snapshot();
  expect(checkSamples(plugin, files["tests.json"])).toEqual({ passed: 2, expectedFailures: 1 });
  const data = { ...positive, ports: [...positive.ports].reverse(), properties: { label: "throw new Error('data only')" } };
  expect(checkSamples(plugin, suite(negative, data, negative))).toEqual({ passed: 3, expectedFailures: 2 });
  expect(plugin.registry.snapshot()).toBe(snapshot);
  expect(plugin.trusted).toBe(false);
  expect(catalog.registry.getPlugin(options.id)).toBeUndefined();
});

it("allows any JSON value permitted by the actual properties schema", () => {
  const descriptor = JSON.parse(files["plugin.json"]);
  descriptor.nodeDefinitions[0].propertiesSchema = true;
  const permissive = checked(JSON.stringify(descriptor));
  const cases = [null, false, 0, "text", [1], {}].map(properties => ({ ...positive, properties }));
  expect(checkSamples(permissive, suite(...cases))).toEqual({ passed: cases.length, expectedFailures: 0 });
});

it("requires a positive case and refuses executable fields, ambiguous keys and missing inputs", () => {
  rejects('{"cases":[], "cas\\u0065s":[]}', 4, "");
  rejects('{"cases":[', 4, "");
  rejects(suite(), 4, "/cases");
  rejects(suite(negative), 4, "/cases");
  rejects(suite({ ...positive, ports: undefined }), 4, "/cases/0/ports");
  rejects(suite({ ...positive, expect: true }), 4, "/cases/0/expect");
  rejects(suite(positive, { ...negative, properties: undefined }), 4, "/cases/1/properties");
  rejects(suite({ ...positive, script: "entry.js" }), 4, "/cases/0/script");
  rejects(JSON.stringify({ cases: [positive], "hooks/run~": "entry.js" }), 4, "/hooks~1run~0");
});

it("never counts a bad lookup, a valid property or an unrelated plugin as an expected failure", () => {
  const { typeId, nodeDefinitionVersion } = catalog.registry.snapshot().nodes[0].declaration;
  expect(plugin.registry.getNode(typeId, nodeDefinitionVersion)).toBeDefined();
  rejects(suite(positive, { ...negative, typeId, nodeDefinitionVersion }), 5, "/cases/1/typeId");
  rejects(suite(positive, { ...negative, typeId: "org.example.samples/unknown" }), 5, "/cases/1/typeId");
  rejects(suite(positive, { ...negative, nodeDefinitionVersion: "2.0.0" }), 5, "/cases/1/nodeDefinitionVersion");
  rejects(suite(positive, { ...negative, properties: positive.properties }), 5, "/cases/1/expect");
  rejects(suite({ ...positive, properties: { label: "ok", "extra/key": 0 } }), 5, "/cases/0/properties/extra~1key");
  for (const properties of [{ label: 42 }, { label: "" }, {}])
    rejects(suite({ ...positive, properties }), 5, "/cases/0/properties/label");
});

it("checks every supplied port even when properties are expected to fail", () => {
  const [input, output] = positive.ports;
  for (const [key, value] of Object.entries({
    id: "missing", name: "Changed", direction: "out", kind: "control", typeId: "org.example.other/text", maxConnections: 1,
  })) {
    const ports = [{ ...input, [key]: value }, output];
    rejects(suite(positive, { ...negative, ports }), 5, "/cases/1/ports/0/" + key);
  }
  rejects(suite({ ...positive, ports: [input, input] }), 5, "/cases/0/ports/1/id");
  rejects(suite({ ...positive, ports: [input] }), 5, "/cases/0/ports");
});
