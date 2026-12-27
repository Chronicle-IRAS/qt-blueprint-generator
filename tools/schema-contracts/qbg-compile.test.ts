import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { expect, it } from "vitest";
import { runQbg } from "./qbg-test-utils.js";

const fixtures = resolve(import.meta.dirname, "../../tests/fixtures");
const qt = join(fixtures, "p2b-qt-generation");
const trust = join(qt, "trust.json");

it("previews and regenerates a Qt executable while preserving its implementation and detecting scaffold edits", async () => {
  const root = mkdtempSync(join(tmpdir(), "qbg-compile-"));
  try {
    const input = join(root, "blueprint", "blueprint.json");
    mkdirSync(join(root, "blueprint"));
    const original = readFileSync(join(qt, "blueprint.json"), "utf8");
    writeFileSync(input, original);
    const output = join(root, "generated");
    const args = ["compile", input, "--trust", trust];
    const logic = "src/modules/compute/implementation/logic.cpp";

    const preview = await runQbg([...args, "--dry-run"]);
    expect(preview.status).toBe(0);
    expect(preview.json.data).toMatchObject({
      output, dryRun: true, scaffold: true, buildTarget: "generated_app", steps: 2, hasUiPage: true,
    });
    expect(preview.json.data.files).toContainEqual(expect.objectContaining({
      path: logic, action: "create", protected: true,
    }));
    expect(existsSync(output)).toBe(false);
    expect(preview.stdout).not.toContain("sourceText");

    const created = await runQbg([...args, "-o", output]);
    expect(created.status).toBe(0);
    expect(created.json.data).toEqual({ ...preview.json.data, dryRun: false });
    expect(readFileSync(join(output, "CMakeLists.txt"), "utf8")).toContain(logic);
    expect(readFileSync(input, "utf8")).toBe(original);

    const handWritten = "// hand-written implementation\r\n";
    writeFileSync(join(output, logic), handWritten);
    const changed = JSON.parse(original);
    changed.nodes.find((n: { id: string }) => n.id === "compute").properties.name = "计算";
    writeFileSync(input, JSON.stringify(changed));
    const updated = await runQbg(args);
    expect(updated.status).toBe(0);
    expect(updated.json.data.files).toContainEqual(expect.objectContaining({ path: logic, action: "preserve" }));
    expect(updated.json.data.files).toContainEqual(expect.objectContaining({
      path: "src/modules/compute/contract.h", action: "update",
    }));
    expect(readFileSync(join(output, logic), "utf8")).toBe(handWritten);

    writeFileSync(join(output, "src/main.cpp"), "// custom entry point");
    const blocked = await runQbg(args);
    expect(blocked.status).toBe(6);
    expect(blocked.json.data.files).toContainEqual(expect.objectContaining({ path: "src/main.cpp", action: "conflict" }));
    expect(readFileSync(join(output, "src/main.cpp"), "utf8")).toBe("// custom entry point");
    expect(readFileSync(join(output, logic), "utf8")).toBe(handWritten);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
}, 60_000);

it.each([
  ["invalid/port-direction-enum", 4, "SCHEMA_INVALID"],
  ["semantic-only/dangling-endpoint", 5, "SEMANTIC_INVALID"],
  ["valid/empty-structural-document", 7, "UNIT_SELECTION_UNSUPPORTED"],
] as const)("keeps validation and target failures distinct for %s", async (fixture, exitCode, code) => {
  const input = join(fixtures, "blueprint-v2", fixture + ".json");
  const result = await runQbg(["compile", input, "--dry-run"]);
  expect(result.status).toBe(exitCode);
  expect(result.json).toMatchObject({ ok: false, exitCode, error: { code } });
  expect(result.json.diagnostics.length).toBeGreaterThan(0);
}, 20_000);

it("requires an explicit destination for standalone files", async () => {
  const result = await runQbg(["compile", join(qt, "blueprint.json"), "--trust", trust, "--dry-run"]);
  expect(result.status).toBe(2);
  expect(result.json.error.message).toContain("-o");
}, 20_000);
