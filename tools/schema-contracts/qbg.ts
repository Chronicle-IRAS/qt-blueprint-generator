import { parseArgs } from "node:util";
import {
  compact, context, decode, failure, inspectPath, localPath, readText, sourceFile, usage, QbgError, type Envelope, type Result,
} from "./qbg-core.js";
import { inspect, plugins, topology, validate } from "./qbg-inspect.js";
import { apply } from "./qbg-apply.js";
import { init, suggest } from "./qbg-project.js";
import { compile } from "./qbg-compile.js";

const commands = {
  init: { syntax: "<dir> [--name TEXT] [--target ID]", options: ["name", "target"] },
  compile: { syntax: "<file> [-o DIR] [--dry-run]", options: ["output", "dry-run"] },
  apply: { syntax: "<file> --ops <path|-> [--dry-run] [--expect-sha256 HASH]", options: ["ops", "dry-run", "expect-sha256"] },
  suggest: { syntax: "<file> --prompt TEXT [--mode draft|connect|modify]", options: ["prompt", "mode"] },
  "project inspect": { syntax: "<dir>", options: ["offset"] },
  "plugins list": { syntax: "", options: [] },
  "plugins describe": { syntax: "<pluginId>", options: [] },
  topology: { syntax: "<file>", options: ["offset"] },
  validate: { syntax: "<file>", options: ["offset"] },
} as const;

const flags = {
  json: { type: "boolean" },
  help: { type: "boolean", short: "h" },
  trust: { type: "string" },
  offset: { type: "string" },
  output: { type: "string", short: "o" },
  name: { type: "string" }, target: { type: "string" },
  prompt: { type: "string" }, mode: { type: "string" },
  ops: { type: "string" }, "dry-run": { type: "boolean" }, "expect-sha256": { type: "string" },
} as const;

export function help(): string {
  return ["qbg — Blueprint v2",
    ...Object.entries(commands).map(([name, cmd]) =>
      "  qbg " + name + (cmd.syntax ? " " + cmd.syntax : "") + (cmd.options.some(o => o === "offset") ? " [--offset N]" : "")),
    "Use --json for one structured reply. --trust FILE explicitly selects a trusted catalog.",
    "Without --trust, qbg only uses the bundled Qt catalogs. No project code is executed.",
  ].join("\n");
}

function parse(args: string[]) {
  try {
    return parseArgs({ args, options: flags, allowPositionals: true, tokens: true });
  } catch (e) { return usage(e instanceof Error ? e.message : "Invalid arguments"); }
}

async function operations(path: string, stdin?: string): Promise<string> {
  if (path !== "-") return readText(localPath(path), 2);
  if (stdin !== undefined) return stdin;
  if (process.stdin.isTTY) usage("Supply a JSON array on stdin or pass --ops FILE");
  const chunks: Buffer[] = [];
  let size = 0;
  for await (const chunk of process.stdin) {
    size += chunk.length;
    if (size > 8 * 1024 * 1024) throw new QbgError(2, "RESOURCE_LIMIT", "Operations exceed 8 MiB");
    chunks.push(chunk);
  }
  return decode(Buffer.concat(chunks), 2);
}

export async function run(args: string[], stdin?: string): Promise<Envelope> {
  // Keep the operation name available for errors raised by parseArgs itself.
  const prefix = args.slice(0, args[0] === "project" || args[0] === "plugins" ? 2 : 1).join(" ");
  let command = Object.hasOwn(commands, prefix) ? prefix : "";
  const ok = ({ data, diagnostics = [] }: Result): Envelope =>
    compact({ ok: true, command, exitCode: 0, data, diagnostics });
  try {
    const { values: options, positionals: words, tokens } = parse(args);
    command = words.splice(0, words[0] === "plugins" || words[0] === "project" ? 2 : 1).join(" ");
    if (options.help || (!command && !args.length)) {
      command = "help";
      return ok({ data: { text: help() } });
    }
    if (!Object.hasOwn(commands, command)) usage("Unknown or missing command. Run qbg --help.");
    const spec = commands[command as keyof typeof commands];
    const allowed = new Set(["json", "trust", ...spec.options]);
    const seen = new Set<string>();
    for (const token of tokens) if (token.kind === "option") {
      if (!allowed.has(token.name)) usage("--" + token.name + " is not valid for " + command);
      if (seen.has(token.name)) usage("Duplicate option --" + token.name);
      if (token.value !== undefined && !token.value.trim()) usage("Expected a value for --" + token.name);
      seen.add(token.name);
    }
    if (words.length !== (spec.syntax.startsWith("<") ? 1 : 0) || words.some(w => !w.trim()))
      usage("Expected qbg " + command + " " + spec.syntax);
    const [arg] = words;
    const offset = Number(options.offset ?? 0);
    if (!Number.isSafeInteger(offset) || offset < 0 || (options.offset && !/^\d+$/.test(options.offset)))
      usage("--offset must be a nonnegative integer");
    if (command.startsWith("plugins ")) return ok(plugins(await context(options.trust), arg));
    if (command === "init")
      return ok(await init(await context(options.trust), arg, { name: options.name, target: options.target }));
    if (command === "apply") {
      if (!options.ops) usage("Expected --ops FILE or --ops -");
      if (options["expect-sha256"] && !/^[a-f0-9]{64}$/i.test(options["expect-sha256"]))
        usage("--expect-sha256 requires a 64-character hexadecimal digest");
    }
    if (command === "suggest" && !options.prompt) usage("Expected --prompt TEXT");
    const source = await sourceFile(command === "project inspect" ? await inspectPath(arg) : localPath(arg));
    const ctx = await context(options.trust, source);
    switch (command) {
      case "project inspect": return ok(inspect(ctx, source, offset));
      case "topology": return ok(topology(ctx, source, offset));
      case "validate": return ok(validate(ctx, source, offset));
      case "compile": return ok(await compile(ctx, source, { output: options.output, dryRun: !!options["dry-run"] }));
      case "suggest": return ok(await suggest(ctx, source, options.prompt!, options.mode));
      case "apply": return ok(await apply(ctx, source, await operations(options.ops!, stdin), {
        expectedSha256: options["expect-sha256"]?.toLowerCase(), dryRun: !!options["dry-run"],
      }));
      default: return usage("Unknown command");
    }
  } catch (e) { return failure(command, e); }
}
