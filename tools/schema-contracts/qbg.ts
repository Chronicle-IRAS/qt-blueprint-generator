import { parseArgs } from "node:util";
import {
  compact, context, failure, inspectPath, localPath, sourceFile, usage, type Envelope, type Result,
} from "./qbg-core.js";
import { inspect, plugins, topology, validate } from "./qbg-inspect.js";

const commands = {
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

export async function run(args: string[]): Promise<Envelope> {
  let command = args.length && Object.hasOwn(commands, args[0]) ? args[0] : "";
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
    const source = await sourceFile(command === "project inspect" ? await inspectPath(arg) : localPath(arg));
    const ctx = await context(options.trust);
    switch (command) {
      case "project inspect": return ok(inspect(ctx, source, offset));
      case "topology": return ok(topology(ctx, source, offset));
      case "validate": return ok(validate(ctx, source, offset));
      default: return usage("Unknown command");
    }
  } catch (e) { return failure(command, e); }
}
