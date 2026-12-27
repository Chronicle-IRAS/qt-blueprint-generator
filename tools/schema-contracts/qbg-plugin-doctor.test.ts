import { createHash } from "node:crypto";
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, beforeEach, expect, it } from "vitest";
import { doctorPlugin } from "./qbg-plugin-doctor.js";
import { scaffold } from "./qbg-plugin-scaffold.js";
import { QBG_VERSION } from "./qbg-version.js";

const pluginId = "org.example.demo";
let root: string, directory: string, file: string, trust: string;
beforeEach(() => {
  root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg-doctor-")));
  directory = join(root, "演示 插件");
  file = join(directory, "plugin.json");
  trust = join(root, "reviewed.json");
  mkdirSync(directory);
  const files = scaffold({ id: pluginId, name: "Demo", version: "1.0.0", type: "node" });
  for (const [name, text] of Object.entries(files)) writeFileSync(join(directory, name), text);
});
afterEach(() => rmSync(root, { recursive: true, force: true }));

it("reports compatible but untrusted declarations without reading nearby trust or writing files", async () => {
  writeFileSync(join(directory, "trust.json"), "not a trust bundle");
  const contents = () => readdirSync(directory).sort().map(name => [name, readFileSync(join(directory, name), "utf8")]);
  const before = contents();
  const { data } = await doctorPlugin(directory);
  expect(data).toMatchObject({
    cliVersion: QBG_VERSION, directory, file, pluginId, version: "1.0.0", trust: "builtin", trusted: false,
    checks: { directory: "passed", trust: "passed", contract: "passed", dependencies: "passed" },
    compatibility: { pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2] },
    dependencies: [], nextSteps: expect.arrayContaining([expect.stringContaining("--trust")]),
  });
  expect(contents()).toEqual(before);
  expect(readdirSync(root)).toEqual(["演示 插件"]);
}, 20_000);

it("recognizes an explicit matching lock without persisting it", async () => {
  const text = readFileSync(file, "utf8");
  const descriptor = JSON.parse(text);
  const { pluginId, version, package: pkg, pluginApiVersion } = descriptor.manifest;
  const sha256 = createHash("sha256").update(text).digest("hex");
  const bundle = JSON.stringify({ descriptors: [descriptor], trustedLocks: [
    { pluginId, version, package: pkg, pluginApiVersion, sha256 },
  ] });
  writeFileSync(trust, bundle);
  expect((await doctorPlugin(directory, trust)).data).toMatchObject({ trust, trusted: true, sha256 });
  expect((await doctorPlugin(directory)).data).toMatchObject({ trusted: false });
  // A formatting-only change also requires the exact bytes to be reviewed again.
  writeFileSync(file, text + "\n");
  await expect(doctorPlugin(directory, trust)).rejects.toMatchObject({
    exitCode: 5, code: "DESCRIPTOR_LOCK_MISMATCH",
    data: { trusted: null, nextSteps: expect.arrayContaining([expect.stringContaining("SHA-256")]) },
  });
  expect(readFileSync(trust, "utf8")).toBe(bundle);
}, 25_000);

it("reports a resolved dependency without treating its provider as authorization for the plugin", async () => {
  const descriptor = JSON.parse(readFileSync(file, "utf8"));
  const dependencies = [{ pluginId: "org.blueprint.core", version: "0.1.0" }];
  descriptor.manifest.dependencies = dependencies;
  writeFileSync(file, JSON.stringify(descriptor));
  expect((await doctorPlugin(directory)).data).toMatchObject({
    trusted: false, dependencies, checks: { dependencies: "passed" },
  });
}, 20_000);

it("identifies a missing descriptor and leaves the directory empty", async () => {
  const empty = join(root, "empty");
  mkdirSync(empty);
  await expect(doctorPlugin(empty)).rejects.toMatchObject({
    exitCode: 3, diagnostics: expect.arrayContaining([expect.objectContaining({ file: join(empty, "plugin.json") })]),
    data: { directory: empty, trusted: null, nextSteps: expect.arrayContaining([expect.stringContaining("plugin.json")]),
      checks: { directory: "failed", trust: "passed", contract: "skipped", dependencies: "skipped" } },
  });
  expect(readdirSync(empty)).toEqual([]);
}, 20_000);

it("preserves registry locations and recovery hints for a missing dependency", async () => {
  const descriptor = JSON.parse(readFileSync(file, "utf8"));
  descriptor.manifest.dependencies = [{ pluginId: "org.example.absent", version: "1.0.0" }];
  writeFileSync(file, JSON.stringify(descriptor));
  await expect(doctorPlugin(directory)).rejects.toMatchObject({
    exitCode: 5,
    diagnostics: expect.arrayContaining([expect.objectContaining({
      code: "DEPENDENCY_MISSING", file, path: expect.stringContaining("/dependencies/0"), hint: expect.any(String),
    })]),
    data: { cliVersion: QBG_VERSION, pluginId, trusted: null,
      checks: { directory: "passed", trust: "passed", contract: "failed", dependencies: "failed" },
      nextSteps: expect.arrayContaining([expect.stringContaining("--trust")]) },
  });
}, 20_000);

it("preserves successful directory and catalog checks on an incompatible API", async () => {
  const descriptor = JSON.parse(readFileSync(file, "utf8"));
  descriptor.manifest.pluginApiVersion = "99.0";
  writeFileSync(file, JSON.stringify(descriptor));
  await expect(doctorPlugin(directory)).rejects.toMatchObject({
    exitCode: 5, diagnostics: expect.arrayContaining([expect.objectContaining({ code: "DESCRIPTOR_API_UNSUPPORTED", file })]),
    data: { directory, checks: { directory: "passed", trust: "passed", contract: "failed" } },
  });
}, 20_000);

it("retains independent directory and trust failures and never falls back to the built-in catalog", async () => {
  writeFileSync(trust, "not-json");
  await expect(doctorPlugin(directory, trust)).rejects.toMatchObject({
    exitCode: 3, data: { directory, trusted: null,
      checks: { directory: "passed", trust: "failed", contract: "skipped", dependencies: "skipped" } },
    diagnostics: expect.arrayContaining([expect.objectContaining({ file: trust, hint: expect.any(String) })]),
  });
  const absent = join(root, "missing");
  await expect(doctorPlugin(absent, trust)).rejects.toMatchObject({
    exitCode: 3, data: { cliVersion: QBG_VERSION, checks: { directory: "failed", trust: "failed" } },
    diagnostics: expect.arrayContaining([expect.objectContaining({ file: trust }),
      expect.objectContaining({ file: absent, hint: expect.any(String) })]),
  });
  expect(readdirSync(root).sort()).toEqual(["reviewed.json", "演示 插件"]);
}, 25_000);
