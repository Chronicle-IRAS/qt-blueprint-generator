// Build the read-only qbg views and in-memory editor with this package's
// toolchain. Neither npm install nor build:qbg is needed in schema-contracts.
import { lstatSync, mkdirSync, readFileSync, realpathSync, renameSync, unlinkSync, writeFileSync } from "node:fs";
import { randomUUID } from "node:crypto";
import { dirname, isAbsolute, join, relative, resolve } from "node:path";
import ts from "typescript";

const pkg = dirname(import.meta.dirname);
const repo = resolve(pkg, "../..");
const src = join(repo, "tools/schema-contracts");
const out = join(pkg, "vendor/qbg");
const outputs = new Map();
const program = ts.createProgram({
  rootNames: ["qbg-inspect.ts", "qbg-apply-edits.ts"].map(name => join(src, name)),
  options: {
    rootDir: src, outDir: join(out, "tools/schema-contracts"),
    strict: true, skipLibCheck: true, noEmitOnError: true, declaration: true,
    target: ts.ScriptTarget.ES2023, module: ts.ModuleKind.NodeNext, moduleResolution: ts.ModuleResolutionKind.NodeNext,
    typeRoots: [join(pkg, "node_modules/@types")], types: ["node"],
    paths: {
      ajv: [join(pkg, "node_modules/ajv/dist/ajv.d.ts")],
      "ajv/*": [join(pkg, "node_modules/ajv/*")],
    },
  },
});
const result = program.emit(undefined, (file, data) => outputs.set(resolve(file), Buffer.from(data)));
if (result.emitSkipped) {
  throw new Error(ts.formatDiagnostics(result.diagnostics, ts.createCompilerHost(program.getCompilerOptions())));
}
for (const file of [
  "schemas/blueprint-v2.schema.json", "schemas/plugin-descriptor-v1.schema.json",
  "examples/blueprint-v2-editor/trust.json", "examples/blueprint-v2-editor/pipeline.json",
]) {
  outputs.set(join(out, file), readFileSync(join(repo, file)));
}

// Only replace files emitted by this build. Never recursively delete a
// pre-existing directory or follow a redirected build output.
const checked = new Set([pkg]);
function ensureDirectory(dir) {
  if (checked.has(dir)) return;
  ensureDirectory(dirname(dir));
  if (!lstatSync(dir, { throwIfNoEntry: false })) mkdirSync(dir);
  if (!lstatSync(dir).isDirectory() || relative(dir, realpathSync.native(dir))) {
    throw new Error("Unsafe qbg output directory");
  }
  checked.add(dir);
}
for (const [file, data] of outputs) {
  const path = relative(out, file);
  if (isAbsolute(path) || path.startsWith("..")) throw new Error("Unexpected qbg output path");
  ensureDirectory(dirname(file));
  const existing = lstatSync(file, { throwIfNoEntry: false });
  if (existing) {
    if (!existing.isFile() || existing.nlink !== 1) throw new Error("Unsafe qbg output file");
    if (readFileSync(file).equals(data)) continue;
  }
  const temp = file + "." + randomUUID();
  writeFileSync(temp, data, { flag: "wx" });
  try {
    renameSync(temp, file);
  } catch (error) {
    unlinkSync(temp);
    throw error;
  }
}
