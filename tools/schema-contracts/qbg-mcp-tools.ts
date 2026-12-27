// MCP tools and the CLI use the same command runner, never a subprocess.
import { lstatSync, realpathSync } from "node:fs";
import path from "node:path";
import { Ajv2020 } from "ajv/dist/2020.js";
import { fileIdentity, localPathChain, rejectNativeReparsePoints } from "./blueprint-store-paths.js";
import { type Envelope, failure, localPath, QbgError } from "./qbg-core.js";
import { resolveCompileOutput } from "./qbg-compile.js";

export type Run = (args: string[], stdin?: string) => Promise<Envelope>;
export class RpcError extends Error {
  constructor(readonly code: number, message: string, readonly data?: unknown) { super(message); }
}

const text = { type: "string", minLength: 1 };
const file = { ...text, description: "Blueprint JSON path under the server root." };
const offset = { type: "integer", minimum: 0, maximum: Number.MAX_SAFE_INTEGER };
const dryRun = { type: "boolean", default: true, description: "Preview only. Set false after reviewing the changes." };
const expectedSha256 = { type: "string", pattern: "^[0-9a-fA-F]{64}$", description: "Require this prior blueprint digest." };

function tool(name: string, description: string, properties: object, required: string[], readOnlyHint = true) {
  return {
    name, description,
    inputSchema: { type: "object", properties, required, additionalProperties: false },
    annotations: { readOnlyHint, destructiveHint: name === "apply" || name === "compile", openWorldHint: false },
  };
}
export const tools = [
  tool("inspect", "Summarize project, trust, units, nodes and edges.", { dir: text, offset }, ["dir"]),
  tool("plugins", "List trusted plugins or describe one plugin's node and port contracts.",
    { pluginId: { ...text, pattern: "^[^/\\s@]+$" } }, []),
  tool("topology", "Trace connections and cross-unit dependencies.", { file, offset }, ["file"]),
  tool("validate", "Check schema and semantics. Inspect diagnostics before editing.", { file, offset }, ["file"]),
  tool("apply", "Preview or commit one atomic batch of blueprint edits. Use suggest to obtain ops.",
    { file, ops: { type: "array", minItems: 1, maxItems: 256, items: {
      type: "object", properties: { kind: text }, required: ["kind"],
    } }, dryRun, expectedSha256 }, ["file", "ops"], false),
  tool("compile", "Preview or generate Qt files. Handwritten and modified sources are protected.",
    { file, output: { ...text, description: "Output directory under the server root. Defaults to the project's generated directory." }, dryRun },
    ["file"], false),
  tool("suggest", "Preview an offline edit proposal without writing.",
    { file, prompt: text, mode: { enum: ["draft", "connect", "modify"] } }, ["file", "prompt"]),
  tool("init", "Create an empty project and its trust bundle. Requires explicit confirmation.",
    { dir: text, name: text, target: text, confirm: { type: "boolean", const: true } }, ["dir", "confirm"], false),
];

type Args = {
  dir: string; file: string; offset?: number; pluginId?: string; output?: string;
  dryRun?: boolean; expectedSha256?: string; prompt: string; mode?: string; name?: string; target?: string;
};
const ajv = new Ajv2020({ strict: true, ownProperties: true });
const validators = new Map(tools.map(t => [t.name, ajv.compile<Args>(t.inputSchema)]));

class OutsideRoot extends Error {}

// Re-check every existing component when a queued call starts. The CLI also
// checks implicit paths and repeats its own safety checks before committing.
function bindRoot(root: string) {
  const base = localPath(root);
  const stat = lstatSync(base, { bigint: true });
  if (!stat.isDirectory()) throw new QbgError(3, "MCP_UNSAFE_PATH", "Choose an ordinary local directory for --root.");
  const canonical = realpathSync.native(base);
  const ancestors = localPathChain(base);
  return async (input: string): Promise<string> => {
    if (/^[\\/]{2}|^[a-z]:(?![\\/])/i.test(input)) throw new OutsideRoot();
    const relative = path.relative(base, path.resolve(base, input));
    if (relative === ".." || relative.startsWith(".." + path.sep) || path.isAbsolute(relative))
      throw new OutsideRoot();
    const target = path.resolve(base, relative);
    try {
      localPath(target);
      const now = lstatSync(base, { bigint: true });
      if (!now.isDirectory() || fileIdentity(now) !== fileIdentity(stat) || realpathSync.native(base) !== canonical)
        throw new OutsideRoot();
      let current = base;
      const paths = [...ancestors];
      for (const component of relative.split(path.sep)) {
        if (!component) continue;
        current = path.join(current, component);
        const info = lstatSync(current, { throwIfNoEntry: false });
        if (!info) break;
        if (!info.isDirectory() && !(info.isFile() && info.nlink === 1)) throw new OutsideRoot();
        paths.push(current);
      }
      await rejectNativeReparsePoints(paths);
    } catch { throw new OutsideRoot(); }
    return target;
  };
}

function rejected(command: string, message: string, outside = false): Envelope {
  return failure(command, new QbgError(outside ? 3 : 2, outside ? "MCP_UNSAFE_PATH" : "MCP_INVALID_ARGUMENTS", message));
}

export function bindTools(run: Run, root: string) {
  const within = bindRoot(root);
  return async (name: string, args: unknown, ops?: string): Promise<Envelope> => {
    const validate = validators.get(name);
    if (!validate) throw new RpcError(-32602, "Unknown tool. See tools/list.");
    if (!validate(args)) return rejected(name, ajv.errorsText(validate.errors, { dataVar: "arguments" }));
    try {
      const page = args.offset === undefined ? [] : ["--offset", String(args.offset)];
      const preview = args.dryRun === false ? [] : ["--dry-run"];
      switch (name) {
        case "inspect": return run(["project", "inspect", await within(args.dir), ...page]);
        case "plugins": return run(args.pluginId ? ["plugins", "describe", "--", args.pluginId] : ["plugins", "list"]);
        case "topology":
        case "validate": return run([name, await within(args.file), ...page]);
        case "apply":
          // Forward the original JSON slice, preserving number tokens and all
          // other spellings for exactly the same checks as CLI stdin.
          if (!ops) return rejected(name, "Missing ops array.");
          return run(["apply", await within(args.file), "--ops", "-", ...preview,
            ...(args.expectedSha256 ? ["--expect-sha256", args.expectedSha256] : [])], ops);
        case "compile": {
          const source = await within(args.file);
          let output: string;
          try {
            output = resolveCompileOutput(source, args.output === undefined ? undefined : await within(args.output));
          } catch (e) {
            if (e instanceof OutsideRoot) throw e;
            if (args.output === undefined && e instanceof QbgError && e.code === "USAGE") {
              // A standalone file may fail validation before an output path is
              // needed. Only run diagnostics until a destination is checked.
              const check = await run(["compile", source, "--dry-run"]);
              if (!check.ok && check.exitCode !== 2) return check;
            }
            return rejected(name, "Provide an explicit output directory for this blueprint.");
          }
          return run(["compile", source, "--output", await within(output), ...preview]);
        }
        case "suggest": return run(["suggest", await within(args.file), "--prompt=" + args.prompt,
          ...(args.mode ? ["--mode", args.mode] : [])]);
        case "init": return run(["init", await within(args.dir), ...(args.name ? ["--name=" + args.name] : []),
          ...(args.target ? ["--target=" + args.target] : [])]);
        default: throw new RpcError(-32602, "Unknown tool.");
      }
    } catch (e) {
      if (e instanceof OutsideRoot) return rejected(name, "Use regular paths under --root, without links.", true);
      throw e;
    }
  };
}
