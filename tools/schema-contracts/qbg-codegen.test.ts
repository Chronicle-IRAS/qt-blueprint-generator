import { createHash } from "node:crypto";
import { expect, it } from "vitest";
import { handleCompileRequest } from "./blueprint-compile.js";
import { qtDescriptors, qtDocument, qtPins, type BlueprintDocument } from "./p2-fixtures.js";
import { renderQt } from "./qbg-codegen.js";

function render(document: BlueprintDocument) {
  const sourceText = JSON.stringify(document);
  const reply = handleCompileRequest({
    protocolVersion: 2, requestId: "test-qbg", operation: "compile",
    sourceText, expectedSha256: createHash("sha256").update(sourceText).digest("hex"),
    registry: { descriptors: qtDescriptors(), trustedLocks: qtPins() },
  });
  if (!reply.canGenerate) throw new Error(JSON.stringify(reply.result.diagnostics));
  const files = renderQt(reply.result.targetIR);
  return { ir: reply.result.targetIR, files, content: new Map(files.map(file => [file.path, file.content])) };
}

it("uses only lowered, trusted identifiers for C++ and exposes the typed module contracts", () => {
  const doc = qtDocument();
  const title = '中文 "title"\n#include "bad.h"\n${bad}';
  doc.nodes.find(n => n.id === "page")!.properties = { name: title, description: "display inputs" };
  const { ir, files, content } = render(doc);
  expect(JSON.parse(content.get("src/contracts/qt-target-ir.json")!)).toEqual(ir);
  const main = content.get("src/main.cpp")!;
  for (const step of ir.body.executionSteps) {
    expect(content.get(step.contractHeaderPath)).toContain(step.className);
    expect(main).toContain(step.factoryName);
    for (const port of step.outputs) expect(main).toContain(port.qtMetaType);
    for (const binding of step.inputBindings) expect(main).toContain(Buffer.from(binding.name).toString("hex"));
  }
  expect(content.get("src/modules/page/contract.h")).toContain(Buffer.from(title).toString("hex"));
  expect(files.filter(f => f.protected).map(f => f.path)).toEqual([
    "src/modules/logic/implementation/logic.cpp", "src/modules/page/implementation/page.cpp",
  ]);
  const cmake = content.get("CMakeLists.txt")!;
  expect(cmake).not.toContain("GLOB");
  for (const file of files) {
    if (file.path.endsWith(".cpp")) expect(cmake).toContain(file.path);
    if (!file.path.endsWith(".json")) expect(file.content).not.toContain("bad.h");
  }
  expect(render(doc).files).toEqual(files);
});

it("keeps an initial U+FEFF in Qt map keys and page titles", () => {
  const doc = qtDocument();
  // QString already names another port. Dropping U+FEFF would merge the two.
  const key = "\uFEFFQString";
  for (const node of doc.nodes) {
    for (const port of node.ports) if (port.name === "int") port.name = key;
  }
  const title = "\uFEFF\uFEFF中文\0🚀";
  doc.nodes.find(n => n.id === "page")!.properties = { name: title, description: "display values" };
  const { content } = render(doc);
  const guarded = (s: string) => 'QString::fromUtf8(QByteArray::fromHex("20' + Buffer.from(s).toString("hex") + '")).mid(1)';
  expect(content.get("src/modules/logic/contract.h")).toContain("outputs.insert(" + guarded(key));
  expect(content.get("src/main.cpp")).toContain("inputs.insert(" + guarded(key));
  expect(content.get("src/modules/page/contract.h")).toContain(guarded(title));
});

it("does not start an event loop in a logic-only executable", () => {
  const doc = qtDocument();
  doc.nodes = doc.nodes.filter(n => n.id !== "page");
  doc.edges = doc.edges.filter(e => e.id === "flow-start" || e.id === "flow-end");
  doc.edges[1].source.nodeId = "logic";
  const { content } = render(doc);
  expect(content.get("src/main.cpp")).not.toContain("app.exec()");
  expect(content.get("CMakeLists.txt")).not.toContain("page.cpp");
});
