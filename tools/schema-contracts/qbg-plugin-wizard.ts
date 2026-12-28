import { createInterface } from "node:readline";
import { PassThrough, type Readable } from "node:stream";
import { setImmediate } from "node:timers/promises";
import { QbgError, usage } from "./qbg-core.js";
import { validateScaffoldField, type ScaffoldOptions } from "./qbg-plugin-scaffold.js";

interface Creation extends ScaffoldOptions { dir: string }
interface Terminal {
  stdin: Readable & { isTTY?: boolean; isRaw: boolean; setRawMode(raw: boolean): unknown };
  stdout: { isTTY?: boolean };
  stderr: NodeJS.WritableStream & { isTTY?: boolean };
}

const fields = [
  ["dir", "Output directory"], ["id", "Plugin ID (e.g. org.example.demo)"],
  ["name", "Plugin name [same as ID]"], ["version", "Version [1.0.0]"], ["type", "Extension type [node]"],
] as const;

function complete({ dir, id, name, version, type }: Partial<Creation>): Creation {
  if (!dir?.trim() || !id?.trim())
    usage("Provide a directory and --id. Example: qbg plugins create demo --id org.example.demo --non-interactive");
  return { dir, id, name: name ?? id, version: version ?? "1.0.0", type: type ?? "node" };
}

export async function creationOptions(
  input: Partial<Creation> & { nonInteractive?: boolean; json?: boolean }, terminal: Terminal = process,
): Promise<Creation> {
  if (input.nonInteractive || input.json || !terminal.stdin.isTTY || !terminal.stdout.isTTY || !terminal.stderr.isTTY)
    return complete(input);
  for (const [key] of fields) {
    if (key !== "dir" && input[key] !== undefined) validateScaffoldField(key, input[key]);
  }
  if (fields.every(([key]) => input[key] !== undefined)) return complete(input);

  const { stdin, stderr } = terminal;
  const options = { ...input };
  const wasRaw = stdin.isRaw, wasFlowing = stdin.readableFlowing;
  // Readline retains its keypress decoder on the input stream after close.
  // Keep it on a disposable stream so a later command sees unmodified stdin.
  const keys = new PassThrough();
  const rl = createInterface({ input: keys, output: stderr, terminal: true, historySize: 0, crlfDelay: Infinity });
  const lines = rl[Symbol.asyncIterator]();
  let closed = false, failed = false;
  const stop = () => rl.close();
  const fail = () => { failed = true; stop(); };
  rl.once("close", () => { closed = true; });
  rl.once("SIGINT", stop);
  // In raw mode the Windows console sends its EOF key as a literal character.
  if (process.platform === "win32") keys.prependListener("keypress", ch => { if (ch === "\x1a") stop(); });
  stdin.once("end", stop).once("close", stop).once("error", fail);
  stderr.once("error", fail);
  try {
    if (!stdin.readable || !stderr.writable) fail();
    else {
      if (!wasRaw) stdin.setRawMode(true);
      stdin.pipe(keys, { end: false });
      stderr.write("Press Enter for defaults or Ctrl+C to cancel.\n");
    }
    for (const [key, label] of fields) {
      if (options[key] !== undefined) continue;
      for (;;) {
        if (!closed) {
          rl.setPrompt(label + ": ");
          rl.prompt();
        }
        const answer = await lines.next();
        if (failed) throw new QbgError(3, "TERMINAL_ERROR", "Could not read plugin options from the terminal.");
        if (closed || answer.done) {
          stderr.write("\n");
          throw new QbgError(2, "PLUGIN_CREATE_CANCELLED", "Plugin creation cancelled. No files written.");
        }
        const value = answer.value.trim();
        if (!value) {
          if (key !== "dir" && key !== "id") break;
          stderr.write("A value is required.\n");
          continue;
        }
        try {
          if (key !== "dir") validateScaffoldField(key, value);
        } catch (error) {
          if (!(error instanceof QbgError) || error.exitCode !== 2) throw error;
          stderr.write(error.message + "\n");
          continue;
        }
        options[key] = value;
        break;
      }
    }
    return complete(options);
  } finally {
    stdin.off("end", stop).off("close", stop).off("error", fail).unpipe(keys);
    stderr.off("error", fail);
    rl.close();
    keys.destroy();
    if (stdin.isRaw !== wasRaw) {
      // Let Windows finish cancelling the pending console read before leaving
      // raw mode. Otherwise the process can wait for a second Enter to exit.
      stdin.pause();
      await setImmediate();
      stdin.setRawMode(wasRaw);
    }
    if (wasFlowing) stdin.resume();
  }
}
