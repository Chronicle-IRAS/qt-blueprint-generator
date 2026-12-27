import { execFile, execFileSync } from "node:child_process";
import { existsSync, readdirSync, statSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { beforeAll } from "vitest";

const here = dirname(fileURLToPath(import.meta.url));
export const qbgBin = join(here, "dist/qbg-cli.js");

// Exercise the shipped bin in a separate process, including on a clean checkout
// with vitest run (without depending on an npm lifecycle script).
beforeAll(() => {
  const built = existsSync(qbgBin) ? statSync(qbgBin).mtimeMs : 0;
  const inputs = [
    ...readdirSync(here).filter(n => n.endsWith(".ts") && !n.endsWith(".test.ts")),
    "build-qbg.mjs", "tsconfig.qbg.json", "tsconfig.json",
    "../../schemas/blueprint-v2.schema.json", "../../schemas/plugin-descriptor-v1.schema.json",
    "../../examples/blueprint-v2-editor/trust.json", "../../examples/blueprint-v2-editor/pipeline.json",
  ];
  if (!built || inputs.some(f => statSync(join(here, f)).mtimeMs > built)) {
    execFileSync(process.execPath, ["build-qbg.mjs"], { cwd: here, timeout: 90_000 });
  }
}, 95_000);

export async function runQbg(args: string[], stdin?: string, cwd = here) {
  const options = args.includes("--json") ? args : [...args, "--json"];
  return new Promise<{ status: number; stdout: string; stderr: string; json: any }>((done, failed) => {
    const child = execFile(process.execPath, [qbgBin, ...options],
      { cwd, windowsHide: true, timeout: 35_000, maxBuffer: 8 * 1024 * 1024 },
      (err, stdout, stderr) => {
        if (err && typeof err.code !== "number") return failed(err);
        try { done({ status: Number(err?.code ?? 0), stdout, stderr, json: JSON.parse(stdout) }); }
        catch { failed(new Error("qbg produced invalid JSON: " + stdout.slice(0, 512) + " " + stderr.slice(0, 512))); }
      });
    child.stdin?.on("error", e => { if ((e as NodeJS.ErrnoException).code !== "EPIPE") failed(e); });
    child.stdin?.end(stdin);
  });
}
