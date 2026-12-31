import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import test from "node:test";
import { blueprintTools } from "../src/blueprint/index.ts";
import type { Arguments } from "../src/contracts.ts";
import { ProposalStore } from "../src/patches/index.ts";
import { projectTools } from "../src/project/index.ts";
import { Workspace } from "../src/workspace/index.ts";

test("the qbg counter validates and each declared module resolves to its own Qt implementation", async t => {
  const root = new URL("./fixtures/counter/", import.meta.url);
  const workspace = await Workspace.open(fileURLToPath(root));
  const store = new ProposalStore(workspace);
  t.after(() => store.dispose());
  const tools = [...blueprintTools(workspace, store), ...projectTools(workspace)];
  async function read(name: string, args: Arguments = {}) {
    const tool = tools.find(tool => tool.name === name && tool.access === "read");
    assert.ok(tool);
    return await tool.execute(args, { sessionId: "fixture", taskId: "inspect", signal: t.signal }) as Arguments;
  }

  const blueprint = await read("validate_blueprint");
  assert.equal(blueprint.valid, true);
  assert.equal(blueprint.semanticValid, true);
  assert.deepEqual(blueprint.diagnostics, []);
  const logic = await read("inspect_node", { nodeId: "logic" });
  assert.match(String(logic.description), /at 8\..*increment by 20/);
  for (const nodeId of ["logic", "page"]) {
    const source = await read("read_source", { nodeId });
    const path = `src/modules/${nodeId}/implementation/${nodeId}.cpp`;
    const text = await readFile(new URL(path, root), "utf8");
    assert.equal(source.path, path);
    assert.equal(source.text, text);
    assert.equal(source.sha256, createHash("sha256").update(text).digest("hex"));
    assert.equal((source.source as Arguments).preserve, true);
    assert.match(text, nodeId === "logic" ? /"count"\), 8/ : /constexpr int step = 20;/);
  }
});
