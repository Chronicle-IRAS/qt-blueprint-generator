import { spawnSync } from "node:child_process";
import { chmodSync, copyFileSync, lstatSync, mkdirSync, readdirSync, writeFileSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const out = join(here, "dist");

// Check every component before writing. Recheck the final tree against this
// build's outputs so old files never enter the package through dist/.
function check(directory, allowed) {
  for (const name of readdirSync(directory)) {
    const child = join(directory, name);
    const stat = lstatSync(child);
    if (stat.isDirectory()) check(child, allowed);
    else if (!stat.isFile() || stat.nlink !== 1) throw new Error("Unsafe qbg build output: " + child);
    else if (allowed && !allowed.has(relative(out, child)))
      throw new Error("Unexpected file in dist/. Move it outside the package and retry: " + child);
  }
}
mkdirSync(out, { recursive: true });
if (!lstatSync(out).isDirectory()) throw new Error("Invalid qbg build directory");
check(out);

const build = spawnSync(process.execPath, [
  "node_modules/typescript/bin/tsc", "-p", "tsconfig.qbg.json", "--listEmittedFiles", "--pretty", "false",
], { cwd: here, encoding: "utf8", stdio: ["ignore", "pipe", "inherit"] });
if (build.error) throw build.error;
if (build.status !== 0) {
  process.stderr.write(build.stdout);
  process.exit(build.status ?? 1);
}
const allowed = new Set(build.stdout.split(/\r?\n/).filter(line => line.startsWith("TSFILE: "))
  .map(line => relative(out, resolve(here, line.slice("TSFILE: ".length)))));
if (!allowed.has(join("tools", "schema-contracts", "qbg-cli.js"))) throw new Error("Missing qbg CLI output");

for (const file of [
  "schemas/blueprint-v2.schema.json", "schemas/plugin-descriptor-v1.schema.json",
  "examples/blueprint-v2-editor/trust.json", "examples/blueprint-v2-editor/pipeline.json",
]) {
  const destination = join(out, file);
  mkdirSync(dirname(destination), { recursive: true });
  copyFileSync(resolve(here, "../..", file), destination);
  allowed.add(relative(out, destination));
}

const bin = join(out, "qbg-cli.js");
writeFileSync(bin, "#!/usr/bin/env node\nimport { main } from './tools/schema-contracts/qbg-cli.js';\nawait main();\n");
chmodSync(bin, 0o755);
allowed.add("qbg-cli.js");
check(out, allowed);
