import { run } from "./qbg.js";
import { failure, type Envelope } from "./qbg-core.js";

function print(reply: Envelope, json: boolean): void {
  if (json) process.stdout.write(JSON.stringify(reply) + "\n");
  else {
    if (reply.data != null) {
      const text = reply.command === "help" ? (reply.data as { text: string }).text : JSON.stringify(reply.data, null, 2);
      process.stdout.write(text + "\n");
    }
    if (!reply.diagnostics.length && reply.error) process.stderr.write(reply.error.message + "\n");
    if (reply.diagnosticCount) process.stderr.write("Showing " + reply.diagnostics.length + " of " + reply.diagnosticCount + " diagnostics.\n");
    for (const d of reply.diagnostics) process.stderr.write(
      d.code + (d.path ? " " + d.path : "") + ": " + d.message +
      ("hint" in d && typeof d.hint === "string" ? " " + d.hint : "") + "\n");
  }
  process.exitCode = reply.exitCode;
}

export async function main(args = process.argv.slice(2)): Promise<void> {
  const json = args.includes("--json");
  try {
    print(await run(args), json);
  } catch (e) { print(failure(args[0] ?? "", e), json); }
}
