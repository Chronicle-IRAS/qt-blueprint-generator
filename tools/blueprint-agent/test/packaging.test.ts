import { strict as assert } from "node:assert";
import { createHash } from "node:crypto";
import { existsSync, linkSync, mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test, type TestContext } from "node:test";

const { addBuild, dependencies, manifest, publish, qbgFiles, smokeTest } =
  await import(new URL("../scripts/package-windows.mjs", import.meta.url).href);
const { notices } = await import(new URL("../scripts/notices.mjs", import.meta.url).href);
const mit = readFileSync(new URL("../../../LICENSE", import.meta.url), "utf8");
const licenses = {
  node: "Node.js contributors deps/openssl deps/uv deps/v8\n" + mit,
  pi: "Earendil Inc.\n" + mit, proxy: "Nathan Rajlich\n" + mit,
};
const entry = { version: "1.0.0", license: "MIT", integrity: "sha512-test" };

function fixture(t: TestContext, name = "runtime") {
  const root = mkdtempSync(join(tmpdir(), "blueprint packaging-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  function put(path: string, text: string | object) {
    const pathName = join(root, path);
    mkdirSync(dirname(pathName), { recursive: true });
    writeFileSync(pathName, typeof text === "string" ? text : JSON.stringify(text));
    return pathName;
  }
  const base = "node_modules/" + name;
  const app = { name: "agent", version: "1.0.0", dependencies: { [name]: entry.version } };
  function lock(extra = {}) {
    put("package-lock.json", {
      lockfileVersion: 3,
      packages: {
        "": app, [base]: entry, "node_modules/compiler": { ...entry, dev: true },
        "node_modules/@types/node": entry, "node_modules/undici-types": entry, ...extra,
      },
    });
  }
  put("package.json", app);
  lock();
  put(base + "/package.json", { name, ...entry });
  put(base + "/index.js", "export default 1");
  put(base + "/LICENSE", mit);
  return { root, put, lock, base };
}

test("ship only locked runtime packages and retain nested notices", t => {
  const { root, put, base, lock } = fixture(t);
  for (const file of [
    "node_modules/unknown/index.js", "node_modules/compiler/index.js", base + "/node_modules/stale/index.js",
    base + "/.env", base + "/test/test.js", base + "/src/example.spec.js", base + "/local.pem",
    base + "/secrets.json", base + "/index.d.ts", base + "/index.js.map", base + "/.history/prior.js",
  ]) put(file, "must stay private");
  const nested = base + "/node_modules/common";
  lock({ [nested]: entry });
  put(nested + "/package.json", { name: "common", ...entry });
  put(nested + "/LICENSE", mit);
  put(nested + "/lib.cjs", "module.exports = 2");
  put(base + "/src/internal/LICENSE.md", "embedded attribution");
  const { contents, packages } = dependencies(root);
  assert.deepEqual([...contents.keys()].sort(), [
    base + "/index.js", nested + "/lib.cjs", nested + "/package.json", base + "/package.json",
  ]);
  const text = notices(packages, "24.18.1", licenses);
  assert.match(text, /embedded attribution/);
  assert.match(text, /common@1\.0\.0/);
  assert.doesNotMatch(text, /must stay private/);
  assert.throws(() => notices(packages, "24.18.1", { ...licenses, node: mit }), /Node\.js/);
  assert.throws(() => notices(packages, "24.18.1", { ...licenses, proxy: licenses.pi }), /upstream/);
  put(nested + "/LICENSE", "MIT");
  assert.throws(() => notices(dependencies(root).packages, "24.18.1", licenses), /unrecognized MIT/);
});

test("reject redirected or unreviewed inputs and lockfile drift", t => {
  const { root, put, base, lock } = fixture(t);
  lock({ "node_modules/../elsewhere": entry });
  assert.throws(() => dependencies(root), /Unexpected package/);
  lock({ [base]: { ...entry, version: "2.0.0" } });
  assert.throws(() => dependencies(root), /Unpinned dependency/);
  lock();
  put(base + "/package.json", { name: "runtime", ...entry, version: "1.0.1" });
  assert.throws(() => dependencies(root), /disagrees/);
  put(base + "/package.json", { name: "runtime", ...entry });
  const addon = put(base + "/addon.node", "");
  assert.throws(() => dependencies(root), /native code/);
  rmSync(addon);
  linkSync(put("outside", "private"), join(root, base, "unsafe.js"));
  assert.throws(() => dependencies(root), /Unsafe input/);
});

test("include just Pi catalog files from the upstream checksum index", t => {
  const { root, base, put } = fixture(t, "@earendil-works/pi-ai");
  const data = base + "/dist/providers/data/";
  const sha = createHash("sha256").update("{}").digest("hex");
  put(data + ".manifest.json", { files: { "deepseek.json": sha } });
  put(data + "deepseek.json", "{}");
  put(data + "machine.json", "private");
  const { contents } = dependencies(root);
  assert.ok(contents.has(data + ".manifest.json"));
  assert.ok(contents.has(data + "deepseek.json"));
  assert.ok(!contents.has(data + "machine.json"));
  put(data + "deepseek.json", "different");
  assert.throws(() => dependencies(root), /checksum/);
  put(data + ".manifest.json", { files: { "../private.json": sha } });
  assert.throws(() => dependencies(root), /catalog path/);
});

test("ignore stale output and require a complete qbg runtime without declarations", t => {
  const { root, put } = fixture(t);
  put("src/cli.ts", "");
  put("src/cli/options.ts", "");
  put("dist/cli.js", "");
  put("dist/cli/options.js", "");
  for (const file of ["dist/old.js", "dist/cli.js.map", "dist/config.json",
    "vendor/qbg/tools/schema-contracts/old.js", "vendor/qbg/tools/schema-contracts/qbg-core.d.ts",
    "vendor/qbg/examples/blueprint-v2-editor/local.json"]) put(file, "must stay private");
  for (const file of qbgFiles) put("vendor/qbg/" + file, "");
  const contents = new Map<string, Buffer>();
  addBuild(root, contents);
  assert.equal(contents.size, 22);
  assert.ok(contents.has("dist/cli/options.js"));
  assert.ok(contents.has("vendor/qbg/tools/schema-contracts/qbg-core.js"));
  assert.ok(contents.has("vendor/qbg/examples/blueprint-v2-editor/trust.json"));
  for (const body of contents.values()) assert.equal(body.length, 0);
  rmSync(join(root, "vendor/qbg/schemas/blueprint-v2.schema.json"));
  assert.throws(() => addBuild(root, new Map()), /ENOENT/);
});

test("manifest hashes deployed bytes independent of file insertion order", t => {
  const { root } = fixture(t);
  const { contents, packages } = dependencies(root);
  const current = () => manifest(contents, packages, "1.0.0", "24.18.1");
  const original = current();
  const reversed = new Map([...contents].reverse());
  assert.equal(manifest(reversed, packages, "1.0.0", "24.18.1"), original);
  assert.equal(JSON.parse(original).packages[0].texts, undefined);
  assert.ok(!original.includes(root));
  contents.set("dist/cli.js", "蓝图");
  assert.notEqual(current(), original);
  assert.equal(JSON.parse(current()).files[0].bytes, 6);
});

test("empty PATH check requires help and two successful protocol replies", t => {
  const { put } = fixture(t);
  const stub = `
    import { readFileSync } from "node:fs";
    if (process.env.PATH || process.env.NODE_PATH || process.env.NODE_OPTIONS ||
        process.env.BLUEPRINT_AGENT_API_KEY || process.cwd() !== process.env.USERPROFILE) process.exit(1);
    if (process.argv[2] === "--help") console.log("serve");
    else {
      const requests = readFileSync(0, "utf8").trim().split("\\n").map(JSON.parse);
      if (requests[0].method !== "initialize" || requests[1].method !== "shutdown" ||
          process.argv[2] !== "serve" || process.argv.length !== 7) process.exit(2);
      console.log(JSON.stringify({jsonrpc:"2.0", id:1, result:requests[0].params}));
      console.log(JSON.stringify({jsonrpc:"2.0", id:2, result:null}));
    }`;
  const cli = put("test program.mjs", stub);
  const result = smokeTest(process.execPath, cli);
  assert.equal(result.emptyPath, true);
  assert.ok(result.helpMs >= 0 && result.initializeShutdownMs >= 0);
  assert.throws(() => smokeTest(process.execPath, put("bad.mjs", stub.replace("id:2", "id:3"))), /handshake/);
});

function busy(code = "EPERM"): never {
  throw Object.assign(new Error(code), { code });
}

test("publication retries temporary Windows errors without repeating validation", async t => {
  const { root } = fixture(t);
  const output = join(root, "release");
  const waits: number[] = [];
  const errors = ["EPERM", "EACCES", "EBUSY"];
  let prepared = 0;
  const result = await publish(output, (stage: string) => {
    ++prepared;
    writeFileSync(join(stage, "checked"), "yes");
    return 42;
  }, {
    move(stage: string, target: string) {
      if (errors.length) busy(errors.shift());
      renameSync(stage, target);
    },
    pause(ms: number) { waits.push(ms); },
  });
  assert.equal(result, 42);
  assert.equal(prepared, 1);
  assert.deepEqual(waits, [50, 100, 200]);
  assert.equal(readFileSync(join(output, "checked"), "utf8"), "yes");
});

test("failed publication cleans only its own directory and never overwrites a competing target", async t => {
  const { root } = fixture(t);
  const output = join(root, "release");
  let stage = "";
  const prepare = (dir: string) => { stage = dir; };
  let attempts = 0;
  await assert.rejects(publish(output, prepare, {
    move() { attempts++; busy(); }, pause() {},
  }), /EPERM/);
  assert.equal(attempts, 7);
  assert.equal(existsSync(stage), false);
  await assert.rejects(publish(output, prepare, {
    move() { busy(); }, pause() { mkdirSync(output); },
  }), /new directory/);
  assert.equal(existsSync(stage), false);
  assert.equal(existsSync(output), true);
  await assert.rejects(publish(join(root, "other"), prepare, {
    move() { busy(); },
    pause() {
      renameSync(stage, join(root, "moved"));
      mkdirSync(stage);
      writeFileSync(join(stage, "keep"), "foreign");
    },
  }), /Staging directory changed/);
  assert.equal(readFileSync(join(stage, "keep"), "utf8"), "foreign");
  await assert.rejects(publish(join(root, "failed"), (dir: string) => {
    stage = dir;
    throw new Error("validation failed");
  }), /validation failed/);
  assert.equal(existsSync(stage), false);
});
