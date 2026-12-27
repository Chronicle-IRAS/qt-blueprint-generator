import childProcess from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { inspectPath, readText, sourceFile } from "./qbg-core.js";

const roots: string[] = [];
function setup() {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "qbg-core-"));
  roots.push(root);
  const file = path.join(root, "blueprint.json");
  fs.writeFileSync(file, '{"projectId":"demo"}');
  return { root, file };
}

afterEach(() => {
  vi.restoreAllMocks();
  for (const root of roots.splice(0)) fs.rmSync(root, { recursive: true, force: true });
});

it.runIf(process.platform === "win32")("fails closed when native Windows reparse attributes mark an input path", async () => {
  const { root, file } = setup();
  vi.spyOn(childProcess, "execFile").mockImplementation(((...args: any[]) => ({
    stdin: { on() { return this; }, end(data: string) {
      args.at(-1)(null, JSON.stringify(JSON.parse(data).map(() => 0x400)), "");
    } },
  })) as any);
  const reads: (() => Promise<unknown>)[] = [
    () => readText(file, 4),
    () => sourceFile(file),
    () => inspectPath(root),
  ];
  for (const read of reads) await expect(read()).rejects.toMatchObject({ exitCode: 3, code: "PATH_UNSAFE" });
});

it.runIf(process.platform === "win32")("fails closed when Windows attribute inspection is unavailable", async () => {
  const { file } = setup();
  vi.spyOn(childProcess, "execFile").mockImplementationOnce(((...args: any[]) => {
    queueMicrotask(() => args.at(-1)(new Error("PowerShell unavailable"), "", ""));
    return { stdin: { on() { return this; }, end() {} } } as any;
  }) as any);
  await expect(readText(file, 4)).rejects.toMatchObject({ exitCode: 3, code: "PATH_UNSAFE" });
});
