import { spawn } from "node:child_process";
import path from "node:path";
import { createInterface } from "node:readline";
import { checkCancelled, unsafe } from "./policy.ts";

// Node lstat identifies symlinks and junctions, but does not expose all Windows
// reparse tags. Use the fixed qbg file attribute check, batching paths as JSON
// on stdin. Neither paths nor workspace content enter the command or environment.
const command = [
  "$ErrorActionPreference='Stop'",
  "[Console]::InputEncoding=[Text.UTF8Encoding]::new($false)",
  "while ($null -ne ($line=[Console]::ReadLine())) {",
  "  $bits = [Text.StringBuilder]::new()",
  "  foreach ($p in (ConvertFrom-Json -InputObject $line)) {",
  "    try { $v = [int][IO.File]::GetAttributes([string]$p) } catch { $v = -1 }",
  "    if ($v -lt 0 -or ($v -band 0x400)) { [void]$bits.Append('1') } else { [void]$bits.Append('0') }",
  "  }",
  "  [Console]::WriteLine($bits.ToString())",
  "}",
].join("\n");

function startProbe() {
  const root = process.env.SystemRoot ?? "C:\\Windows";
  if (!/^[A-Za-z]:[\\/]/.test(root)) unsafe();
  const system = path.join(root, "System32");
  const shell = path.join(system, "WindowsPowerShell", "v1.0");
  const child = spawn(path.join(shell, "powershell.exe"),
    ["-NoLogo", "-NoProfile", "-NonInteractive", "-Command", command], {
      cwd: system, windowsHide: true, stdio: ["pipe", "pipe", "ignore"],
      env: { SystemRoot: root, WINDIR: root, PSModulePath: path.join(shell, "Modules"),
        TEMP: process.env.TEMP, TMP: process.env.TMP },
    });
  const output = createInterface({ input: child.stdout, crlfDelay: Infinity });
  const iterator = output[Symbol.asyncIterator]();
  const stop = () => {
    if (probe?.stop === stop) probe = undefined;
    output.close();
    if (child.exitCode === null && !child.killed) child.kill();
  };
  child.once("error", stop);
  child.once("exit", stop);
  child.stdin.on("error", stop);
  child.stdout.on("error", stop);
  return { input: child.stdin, iterator, stop };
}

// Serialize the pipe so concurrent API calls cannot receive each other's
// results. Reuse the process within a scan, never the result of a prior check.
let probe: ReturnType<typeof startProbe> | undefined;
let idle: NodeJS.Timeout | undefined;
let queue = Promise.resolve();

async function inspect(paths: readonly string[], signal?: AbortSignal): Promise<Set<string>> {
  const excluded = new Set<string>();
  checkCancelled(signal);
  clearTimeout(idle);
  const active = probe ??= startProbe();
  signal?.addEventListener("abort", active.stop, { once: true });
  try {
    for (let i = 0; i < paths.length; i += 128) {
      const chunk = paths.slice(i, i + 128);
      const deadline = setTimeout(active.stop, 10_000);
      try {
        active.input.write(JSON.stringify(chunk) + "\n", "utf8");
        const reply = await active.iterator.next();
        checkCancelled(signal);
        if (reply.done || reply.value.length !== chunk.length || /[^01]/.test(reply.value)) unsafe();
        for (const [index, part] of chunk.entries()) if (reply.value[index] === "1") excluded.add(part);
      } finally {
        clearTimeout(deadline);
      }
    }
    idle = setTimeout(active.stop, 200).unref();
    return excluded;
  } catch {
    active.stop();
    checkCancelled(signal);
    return unsafe();
  } finally {
    signal?.removeEventListener("abort", active.stop);
  }
}

export async function nativeExclusions(paths: readonly string[], signal?: AbortSignal): Promise<Set<string>> {
  checkCancelled(signal);
  if (process.platform !== "win32" || paths.length === 0) return new Set();
  const result = queue.then(() => inspect(paths, signal));
  queue = result.then(() => undefined, () => undefined);
  return result;
}

export async function rejectNativeReparsePoints(paths: readonly string[], signal?: AbortSignal): Promise<void> {
  if ((await nativeExclusions(paths, signal)).size) unsafe();
}
