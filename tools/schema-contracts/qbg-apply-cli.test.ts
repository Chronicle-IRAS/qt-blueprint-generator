import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it } from "vitest";
import { runQbg } from "./qbg-test-utils.js";

it("previews stdin, commits file ops losslessly and rejects a stale digest", async () => {
  const root = await mkdtemp(join(tmpdir(), "qbg-opaque-"));
  try {
    const project = join(root, "blueprint");
    await mkdir(project);
    const file = join(project, "blueprint.json");
    const fixture = new URL("../../tests/fixtures/blueprint-v2/valid/opaque-json-values.json", import.meta.url);
    const text = (await readFile(fixture, "utf8")).replace(/\r?\n/g, "\r\n")
      .replace('42', '900719925474099312345, -0, 1.2300e+04').replace('"中文"', '"\\u4e2d文"');
    const sha256 = createHash("sha256").update(text).digest("hex");
    await writeFile(file, text);
    const ops = JSON.stringify([{ kind: "project-name", value: "新名称" }]);
    const args = ["apply", file, "--expect-sha256", sha256, "--ops"];
    const preview = await runQbg([...args, "-", "--dry-run"], ops);
    expect(preview.status, preview.stderr).toBe(0);
    expect(preview.json.data).toMatchObject({ dryRun: true, writeState: "not-written", sha256,
      semanticValid: false, diff: { projectName: true, nodes: { added: [], modified: [], removed: [] } } });
    expect(preview.json.diagnostics.length).toBeGreaterThan(0);
    expect(await readFile(file, "utf8")).toBe(text);
    expect(await readdir(project)).toEqual(["blueprint.json"]);
    // Keep the operations outside the dedicated Blueprint directory.
    const operations = join(root, "ops.json");
    await writeFile(operations, ops, { flag: "wx" });
    const commit = await runQbg([...args, operations]);
    expect(commit.status, commit.stderr).toBe(0);
    expect(commit.json.data).toMatchObject({ writeState: "verified", sha256: preview.json.data.proposedSha256 });
    const retry = await runQbg([...args, "-"], ops);
    expect(retry.status).toBe(6);
    expect(retry.json.error.code).toBe("CONFLICT");
    expect(await readFile(file, "utf8")).toBe(text.replace('"projectName": ""', '"projectName": "新名称"'));
  } finally { await rm(root, { recursive: true, force: true }); }
}, 30_000);
