import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it } from "vitest";
import { run } from "./qbg.js";
import { runQbg } from "./qbg-test-utils.js";

it("keeps stdout parseable on argument and filesystem failures outside the source tree", async () => {
  const directory = await mkdtemp(join(tmpdir(), "qbg 空目录 "));
  try {
    for (const [args, status] of [
      [["unknown"], 2], [["plugins", "list", "--offset", "2"], 2],
      [["validate", "missing.json"], 3], [["project", "inspect", "."], 3],
    ] as const) {
      const result = await runQbg([...args], undefined, directory);
      expect(result.status).toBe(status);
      expect(result.json).toMatchObject({ ok: false, exitCode: status, error: { message: expect.any(String) } });
      expect(result.stdout.trim().split(/\r?\n/)).toHaveLength(1);
    }
  } finally { await rm(directory, { recursive: true, force: true }); }
}, 35_000);

it("rejects ambiguous options, duplicate object keys and non-UTF8 input", async () => {
  for (const args of [
    ["validate"], ["validate", "a", "b"], ["plugins", "list", "--json", "--json"],
    ["topology", "x", "--offset", "-1"], ["plugins", "describe", "--trust"],
  ]) expect(await run(args)).toMatchObject({ ok: false, exitCode: 2 });
  const dir = await mkdtemp(join(tmpdir(), "qbg-args-"));
  try {
    const file = join(dir, "input.json");
    for (const command of ["validate", "plugins list", "project inspect"])
      expect(await run([...command.split(" "), "--unknown"])).toMatchObject({ exitCode: 2, command });
    await writeFile(file, '{"key":"do-not-echo",\n}');
    const invalid = await run(["validate", file]);
    expect(invalid).toMatchObject({ exitCode: 4, diagnostics: [{ code: "JSON_PARSE_ERROR", hint: expect.any(String) }] });
    expect(JSON.stringify(invalid)).not.toContain("do-not-echo");
    await writeFile(file, '{"n":1,"\\u006e":2}');
    expect(await run(["validate", file])).toMatchObject({ exitCode: 4, error: { code: "DUPLICATE_KEY" } });
    await writeFile(file, Uint8Array.of(0xff, 0xff));
    expect(await run(["validate", file])).toMatchObject({ exitCode: 4, error: { code: "ENCODING_INVALID" } });
    await writeFile(file, '{"trustedLocks":42}');
    expect(await run(["plugins", "list", "--trust", file])).toMatchObject({ exitCode: 3, error: { code: "TRUST_INVALID" } });
  } finally { await rm(dir, { recursive: true, force: true }); }
});
