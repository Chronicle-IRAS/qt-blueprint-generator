import { spawnSync } from "node:child_process";
import { copyFileSync, lstatSync, mkdirSync, readdirSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import dependencies from "./reader-runtime-files.json" with { type: "json" };

const directory = fileURLToPath(new URL(".", import.meta.url));
const schemas = ["blueprint-v2.schema.json", "plugin-descriptor-v1.schema.json"];

// Check every component. A junction above an otherwise ordinary file must
// never let a local configuration file enter the distributed runtime.
function regularFile(root, relative, destination = false) {
  const parts = relative.split("/");
  let path = root;
  for (const [index, name] of parts.entries()) {
    if (!/^[\w-][\w.-]*$/.test(name)) throw new Error("Invalid Reader manifest path");
    path = resolve(path, name);
    const leaf = index === parts.length - 1;
    const entry = lstatSync(path, { throwIfNoEntry: !destination });
    if (!entry) {
      if (!leaf) mkdirSync(path);
    } else if (leaf ? !entry.isFile() : !entry.isDirectory()) {
      throw new Error(`Unexpected file type or symbolic link in Reader path: ${relative}`);
    }
  }
  return path;
}

export function stageReaderAssets(source, output) {
  mkdirSync(output, { recursive: true });
  if (!lstatSync(output).isDirectory()) throw new Error("Invalid Reader output directory");
  writeFileSync(regularFile(output, "package.json", true), '{"type":"module"}\n');

  // Reviewed against the locked ajv/dist/2020.js dependency graph. A new
  // .js or .json file, even inside a dependency, is not a deployment input.
  for (const schema of schemas) {
    const path = `schemas/${schema}`;
    copyFileSync(regularFile(source, path), regularFile(output, path, true));
  }
  for (const dependency of dependencies) {
    const path = `node_modules/${dependency}`;
    copyFileSync(regularFile(source, `tools/schema-contracts/${path}`), regularFile(output, path, true));
  }
}

if (import.meta.main) {
  const output = resolve(process.argv[2] ?? resolve(directory, "../../build/v2-reader"));
  stageReaderAssets(resolve(directory, "../.."), output);
  const scripts = resolve(output, "tools/schema-contracts");
  regularFile(output, "tools/schema-contracts/blueprint-reader-cli.js", true);
  if (readdirSync(scripts, { withFileTypes: true }).some(file => file.isSymbolicLink()))
    throw new Error("Symbolic link in Reader script output directory");
  const compiled = spawnSync(process.execPath, [
    resolve(directory, "node_modules/typescript/bin/tsc"), "-p", resolve(directory, "tsconfig.reader.json"),
    "--outDir", scripts,
  ], { stdio: "inherit" });
  if (compiled.status !== 0) process.exit(compiled.status ?? 1);
}
