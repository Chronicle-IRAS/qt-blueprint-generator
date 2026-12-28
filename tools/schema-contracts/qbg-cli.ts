import { parseArgs } from "node:util";
import { run } from "./qbg.js";
import { context, failure, localPath, usage, type Envelope } from "./qbg-core.js";

function print(reply: Envelope, json: boolean): void {
  if (json) process.stdout.write(JSON.stringify(reply) + "\n");
  else {
    if (reply.data != null) {
      const text = reply.command === "help" || reply.command === "guide" ? (reply.data as { text: string }).text : JSON.stringify(reply.data, null, 2);
      process.stdout.write(text + "\n");
    }
    if (!reply.diagnostics.length && reply.error) process.stderr.write(reply.error.message + "\n");
    if (reply.diagnosticCount) process.stderr.write("Showing " + reply.diagnostics.length + " of " + reply.diagnosticCount + " diagnostics.\n");
    for (const d of reply.diagnostics) process.stderr.write(
      d.code + ("file" in d && typeof d.file === "string" ? " " + d.file : "") +
      (d.path ? " " + d.path : "") + ": " + d.message +
      ("hint" in d && typeof d.hint === "string" ? " " + d.hint : "") + "\n");
  }
  process.exitCode = reply.exitCode;
}

async function mcp(args: string[]): Promise<void> {
  let parsed;
  try {
    parsed = parseArgs({ args, options: {
      root: { type: "string" }, trust: { type: "string" }, help: { type: "boolean", short: "h" },
    }, tokens: true });
  } catch (e) { return usage(e instanceof Error ? e.message : "Invalid MCP arguments"); }
  const options = parsed.tokens.filter(t => t.kind === "option").map(t => t.name);
  if (new Set(options).size !== options.length) usage("Duplicate MCP argument");
  const { root, trust, help } = parsed.values;
  if (help) {
    process.stderr.write("qbg mcp [--root DIR] [--trust FILE] starts a stdio server. See qbg guide.\n");
    return;
  }
  const { serveMcp } = await import("./qbg-mcp.js");
  // Pin explicit declarations for the entire client session. A tool may
  // neither point at a different file nor quietly replace a pinned registry.
  const selected = trust === undefined ? undefined : await context(trust);
  await serveMcp((argv, stdin) => run(argv, stdin, selected), localPath(root ?? process.cwd()));
}

export async function main(args = process.argv.slice(2)): Promise<void> {
  if (args[0] === "mcp") {
    try { await mcp(args.slice(1)); }
    catch (e) {
      const reply = failure("mcp", e);
      process.stderr.write(reply.error!.code + ": " + reply.error!.message + "\n");
      process.exitCode = reply.exitCode;
    }
    return;
  }
  // Treat everything after the option terminator as data, even a plugin
  // ID or filename literally named "--json". Keep parse errors structured.
  const end = args.indexOf("--");
  const json = (end < 0 ? args : args.slice(0, end)).includes("--json");
  try {
    print(await run(args), json);
  } catch (e) { print(failure(args[0] ?? "", e), json); }
}
