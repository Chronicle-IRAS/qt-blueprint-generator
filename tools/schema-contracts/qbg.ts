import { parseArgs } from "node:util";
import {
  compact, context, decode, failure, inspectPath, localPath, readText, sourceFile, usage, QbgError, type Context, type Envelope, type Result,
} from "./qbg-core.js";
import { inspect, plugins, topology, validate } from "./qbg-inspect.js";
import { apply } from "./qbg-apply.js";
import { init, suggest } from "./qbg-project.js";
import { compile } from "./qbg-compile.js";

const commands = {
  guide: { syntax: "", options: [] },
  init: { syntax: "<dir> [--name TEXT] [--target ID]", options: ["name", "target"] },
  compile: { syntax: "<file> [-o DIR] [--dry-run]", options: ["output", "dry-run"] },
  apply: { syntax: "<file> --ops <path|-> [--dry-run] [--expect-sha256 HASH]", options: ["ops", "dry-run", "expect-sha256"] },
  suggest: { syntax: "<file> --prompt TEXT [--mode draft|connect|modify]", options: ["prompt", "mode"] },
  "project inspect": { syntax: "<dir>", options: ["offset"] },
  "plugins list": { syntax: "", options: [] },
  "plugins describe": { syntax: "<pluginId>", options: [] },
  "plugins create": {
    syntax: "[dir] [--id ID] [--name NAME] [--version VERSION] [--type node] [--non-interactive] [--dry-run]",
    options: ["id", "name", "version", "type", "non-interactive", "dry-run"],
  },
  "plugins validate": { syntax: "<dir>", options: [] },
  "plugins test": { syntax: "<dir>", options: [] },
  "plugins pack": { syntax: "<dir> --out DIR [--dry-run]", options: ["out", "dry-run"] },
  "plugins doctor": { syntax: "<dir>", options: [] },
  topology: { syntax: "<file>", options: ["offset"] },
  validate: { syntax: "<file>", options: ["offset"] },
} as const;

const flags = {
  json: { type: "boolean" },
  help: { type: "boolean", short: "h" },
  trust: { type: "string" },
  offset: { type: "string" },
  output: { type: "string", short: "o" },
  id: { type: "string" }, type: { type: "string" }, version: { type: "string" },
  "non-interactive": { type: "boolean" }, out: { type: "string" },
  name: { type: "string" }, target: { type: "string" },
  prompt: { type: "string" }, mode: { type: "string" },
  ops: { type: "string" }, "dry-run": { type: "boolean" }, "expect-sha256": { type: "string" },
} as const;

export function help(): string {
  return ["qbg — Blueprint v2",
    ...Object.entries(commands).map(([name, cmd]) =>
      "  qbg " + name + (cmd.syntax ? " " + cmd.syntax : "") + (cmd.options.some(o => o === "offset") ? " [--offset N]" : "")),
    "  qbg mcp [--root DIR] [--trust FILE]",
    "Run qbg plugins create for the node wizard, or supply DIR and --id with --non-interactive.",
    "Use qbg plugins --help for the complete offline workflow.",
    "Use --json for one structured reply. The mcp server uses JSON-RPC over stdio without --json.",
    "For IDs or paths starting with a dash, put options first, then -- and the value.",
    "Example: qbg plugins describe --json -- -local",
    "--trust FILE explicitly selects a trusted catalog, except on plugins create.",
    "Without --trust, qbg only uses the bundled Qt catalogs. No project code is executed.",
  ].join("\n");
}

function pluginGuide(): string[] {
  return [
    "Build a declarative plugin offline. Run these commands from the parent directory.",
    "  qbg plugins create demo --id org.example.demo --type node --non-interactive --json",
    "  qbg plugins doctor demo --json",
    "  qbg plugins validate demo --json",
    "  qbg plugins test demo --json",
    "  qbg plugins pack demo --out dist --dry-run --json",
    "Review the file list and remove --dry-run to write a .tar.gz archive. No plugin scripts are run.",
    "Creation and packing do not grant trust. Check the descriptor against a separately verified copy.",
    "Use plugins list or plugins describe with --trust FILE to query an explicitly approved catalog.",
  ];
}

function pluginHelp(): string {
  return [
    "qbg plugins — local declarations and catalog queries",
    ...Object.entries(commands).filter(([name]) => name.startsWith("plugins ")).map(([name, cmd]) =>
      ("  qbg " + name + " " + cmd.syntax).trimEnd() + (name === "plugins create" ? "" : " [--trust FILE]")),
    "The wizard prompts for missing values on a terminal. Use DIR and --id for scripts or --json.",
    "Defaults are the plugin ID as name, version 1.0.0 and type node.",
    "Use --json for one structured reply. Use --dry-run on create or pack to preview without writing.",
    "", ...pluginGuide(),
  ].join("\n");
}

export function guide(): string {
  return [
    "1. Start with qbg init DIR --json or qbg project inspect DIR --json. Use data.file and data.sha256.",
    "2. Check qbg plugins list --json, qbg plugins describe org.blueprint.qt --json and qbg topology FILE --json. Follow data.page.nextOffset with --offset.",
    "3. Use qbg suggest FILE --prompt TEXT --json for a local proposal. Extract data.ops as a JSON array.",
    '4. Preview qbg apply FILE --ops OPS.json --dry-run --expect-sha256 SHA --json. Example ops: [{"kind":"project-name","value":"Weather"}].',
    "   Check diagnostics and data.diff. To commit the same operations, remove --dry-run and keep the original SHA. --ops - reads stdin.",
    "5. Run qbg validate FILE --json then qbg compile FILE -o OUT --dry-run --json. Check protected paths. Remove --dry-run to generate the Qt scaffold.",
    "6. Serve qbg mcp --root WORKSPACE over stdio. Tools inspect, plugins, topology, validate, suggest, apply, compile and init share this engine.",
    "   MCP apply and compile preview by default. Set dryRun=false only after review. Use confirm=true for init.",
    "", ...pluginGuide(), "",
    "Use --trust FILE only for an independently verified catalog. A project cannot select a new trust authority.",
    "--json emits {ok,command,exitCode,data,diagnostics,error?}. Exit 0 success, 1 internal, 2 usage, 3 I/O or registry,",
    "4 JSON or schema, 5 semantics, 6 edit or output conflict, 7 compilation. On conflicts inspect again before retrying.",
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

export async function run(args: string[], stdin?: string, trusted?: Context): Promise<Envelope> {
  // Keep the operation name available for errors raised by parseArgs itself.
  const prefix = args.slice(0, args[0] === "project" || args[0] === "plugins" ? 2 : 1).join(" ");
  let command = Object.hasOwn(commands, prefix) ? prefix : "";
  const ok = ({ data, diagnostics = [] }: Result): Envelope =>
    compact({ ok: true, command, exitCode: 0, data, diagnostics });
  try {
    const { values: options, positionals: words, tokens } = parse(args);
    command = words.splice(0, words[0] === "plugins" || words[0] === "project" ? 2 : 1).join(" ");
    const pluginIndex = command === "plugins" && Object.keys(options).every(key => key === "json");
    if (options.help || pluginIndex || (!command && !args.length)) {
      const text = command === "plugins" || command.startsWith("plugins ") ? pluginHelp() : help();
      command = "help";
      return ok({ data: { text } });
    }
    if (!Object.hasOwn(commands, command)) usage("Unknown or missing command. Run qbg --help.");
    const spec = commands[command as keyof typeof commands];
    const allowed = new Set<string>(["json", ...spec.options]);
    if (command !== "plugins create") allowed.add("trust");
    const seen = new Set<string>();
    for (const token of tokens) if (token.kind === "option") {
      if (!allowed.has(token.name)) usage("--" + token.name + " is not valid for " + command);
      if (seen.has(token.name)) usage("Duplicate option --" + token.name);
      if (token.value !== undefined && !token.value.trim()) usage("Expected a value for --" + token.name);
      seen.add(token.name);
    }
    const validCount = command === "plugins create" ? words.length <= 1 :
      words.length === (spec.syntax.startsWith("<") ? 1 : 0);
    if (!validCount || words.some(w => !w.trim()))
      usage("Expected qbg " + command + " " + spec.syntax);
    if (command === "guide") return ok({ data: { text: guide() } });
    const [arg] = words;
    const offset = Number(options.offset ?? 0);
    if (!Number.isSafeInteger(offset) || offset < 0 || (options.offset && !/^\d+$/.test(options.offset)))
      usage("--offset must be a nonnegative integer");
    if (command === "plugins list" || command === "plugins describe")
      return ok(plugins(trusted ?? await context(options.trust), arg));
    if (command.startsWith("plugins ")) {
      const { pluginCommand } = await import("./qbg-plugin.js");
      const reply = await pluginCommand(command, arg, options);
      return "failure" in reply ? reply.failure : ok(reply);
    }
    if (command === "init")
      return ok(await init(trusted ?? await context(options.trust), arg, { name: options.name, target: options.target }));
    if (command === "apply") {
      if (!options.ops) usage("Expected --ops FILE or --ops -");
      if (options["expect-sha256"] && !/^[a-f0-9]{64}$/i.test(options["expect-sha256"]))
        usage("--expect-sha256 requires a 64-character hexadecimal digest");
    }
    if (command === "suggest" && !options.prompt) usage("Expected --prompt TEXT");
    const source = await sourceFile(command === "project inspect" ? await inspectPath(arg) : localPath(arg));
    const ctx = trusted ?? await context(options.trust, source);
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
