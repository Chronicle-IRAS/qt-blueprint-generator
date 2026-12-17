import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { expect, it } from "vitest";
import { handleBlueprintDocumentRequest } from "./blueprint-document-protocol.js";
import { handleCompileRequest } from "./blueprint-compile.js";

it("builds a compilable Qt chain from the editor example's static definitions", async () => {
  const registry = JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/trust.json", import.meta.url), "utf8"));
  const envelope = { protocolVersion: 2, requestId: "qt-example", registry };
  const compile = (sourceText: string) => handleCompileRequest({
    ...envelope, operation: "compile", sourceText,
    expectedSha256: createHash("sha256").update(sourceText).digest("hex"),
  });
  const empty = JSON.stringify({
    schemaVersion: 2, projectId: "example", projectName: "Example", pluginLocks: registry.trustedLocks,
    units: [{ id: "main", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
    nodes: [], edges: [], channels: [], driverBindings: [], extensions: {},
  });
  const preview = async (sourceText: string, edits: unknown[]) => {
    const reply = await handleBlueprintDocumentRequest({ ...envelope, operation: "preview", sourceText, edits });
    expect(reply.canGenerate).toBe(false);
    if (reply.result.status !== "prepared") throw new Error(JSON.stringify(reply.result));
    return reply.result.sourceText;
  };
  const incomplete = await preview(empty, ["start", "logic-module", "ui-page", "end"].map(type => ({
    kind: "add-node", nodeId: type, typeId: "org.blueprint.qt/" + type, unitId: "main",
  })));
  expect(compile(incomplete).canGenerate).toBe(false);
  const edge = (edgeId: string, source: string, target: string, port = "flow") => ({
    kind: "add-edge", edgeId, from: { nodeId: source, portId: port + "-out" },
    to: { nodeId: target, portId: port + "-in" },
  });
  const source = await preview(incomplete, [
    edge("first", "start", "logic-module"), edge("second", "logic-module", "ui-page"),
    edge("last", "ui-page", "end"), edge("text", "logic-module", "ui-page", "message"),
    edge("number", "logic-module", "ui-page", "count"),
    { kind: "node-property", sourceIndex: 1, property: "description", valueLiteral: '"Produce the two values"' },
  ]);
  expect(JSON.parse(source).nodes[1].properties.description).toBe("Produce the two values");
  expect(compile(source)).toMatchObject({ canGenerate: true, result: { status: "compiled" } });
});
