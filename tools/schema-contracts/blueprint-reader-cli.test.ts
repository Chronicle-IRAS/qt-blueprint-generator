import { spawn, spawnSync } from "node:child_process";
import { readFileSync, mkdtempSync, rmSync, mkdirSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { afterAll, beforeAll, expect, it } from "vitest";
const cwd = fileURLToPath(new URL(".", import.meta.url));
const temporary = mkdtempSync(resolve(tmpdir(), "读取-reader-"));
const runtime = resolve(temporary, "部署");
const entry = resolve(runtime, "tools/schema-contracts/blueprint-reader-cli.js");
beforeAll(() => {
  const result = spawnSync(process.execPath, [resolve(cwd, "build-reader.mjs"), runtime], { encoding: "utf8" });
  expect(result.status, result.stderr + result.stdout).toBe(0);
}, 30000);
afterAll(() => rmSync(temporary, { recursive: true, force: true }));
const request = () => ({ protocolVersion: 1, requestId: "温度-1", sourceText: readFileSync(resolve(cwd, "../../tests/fixtures/plugin-descriptors/blueprint.json"), "utf8"), registry: { descriptors: [], trustedLocks: [] } });
function invoke(input: string | Buffer) {
  return spawnSync(process.execPath, [entry], { input, encoding: "utf8", maxBuffer: 40 * 1024 * 1024, timeout: 15000, cwd: temporary });
}
it("runs compiled and relocated without source TS, reads Unicode and waits for stdin EOF", async () => {
  const child = spawn(process.execPath, [entry], { cwd: temporary });
  const exit = new Promise(resolve => child.on("close", resolve));
  let output = ""; child.stdout.on("data", data => { output += data; });
  child.stdin.write(JSON.stringify(request()));
  await new Promise(resolve => setTimeout(resolve, 100));
  expect(output).toBe("");
  child.stdin.end(); await exit;
  expect(output).not.toBe("");
  expect(JSON.parse(output)).toMatchObject({ status: "read", requestId: "温度-1", canGenerate: false });
});
it.each(["{", "{}{}", "", Buffer.from([0xff, 0xc0, 0x80])])("returns exactly one bounded error for malformed bytes or multiple requests", input => {
  const result = invoke(input); expect(result.status, result.stderr).toBe(0);
  expect(JSON.parse(result.stdout)).toMatchObject({ status: "error", canGenerate: false });
});
it("rejects oversize stdin and source before parsing a blueprint", () => {
  const input = invoke(" ".repeat(32 * 1024 * 1024 + 1));
  expect(JSON.parse(input.stdout)).toMatchObject({ status: "error", diagnostics: [{ code: "REQUEST_TOO_LARGE" }] });
  const source = invoke(JSON.stringify({ ...request(), sourceText: "x".repeat(8 * 1024 * 1024 + 1) }));
  expect(JSON.parse(source.stdout)).toMatchObject({ status: "error", diagnostics: [{ code: "SOURCE_TOO_LARGE" }] });
}, 20000);
it("keeps request correlation when diagnostics make the reply exceed its output limit", () => {
  const value = request();
  const document = JSON.parse(value.sourceText);
  document.nodes[0].ports = Array.from({ length: 60000 }, () => ({ ...document.nodes[0].ports[0] }));
  const result = invoke(JSON.stringify({ ...value, sourceText: JSON.stringify(document) }));
  expect(result.status, result.stderr).toBe(0);
  expect(JSON.parse(result.stdout)).toMatchObject({ requestId: "温度-1", status: "error", diagnostics: [{ code: "REPLY_TOO_LARGE" }] });
}, 20000);
it("uses the compiled relocated v2 load/preview/save closure and retains exact untouched bytes",()=>{
 const directory=resolve(temporary,"standalone");mkdirSync(directory);const sourceText=request().sourceText;writeFileSync(resolve(directory,"blueprint.json"),sourceText);
 const base={protocolVersion:2,requestId:"v2-relocated",registry:{descriptors:[],trustedLocks:[]}};
 const send=(operation:string,payload:object)=>{const result=invoke(JSON.stringify({...base,operation,...payload}));expect(result.status,result.stderr).toBe(0);return JSON.parse(result.stdout);};
 const loaded=send("load",{directory});expect(loaded).toMatchObject({protocolVersion:2,operation:"load",writable:true,result:{status:"loaded"}});
 const edits=[{kind:"project-name",value:"relocated edit"}];const preview=send("preview",{sourceText,edits});expect(preview.result.status).toBe("prepared");expect(readFileSync(resolve(directory,"blueprint.json"),"utf8")).toBe(sourceText);
 const saved=send("save",{directory,sourceText,expectedSha256:loaded.result.sha256,edits});expect(saved.result).toMatchObject({status:"saved",writeState:"verified"});expect(readFileSync(resolve(directory,"blueprint.json"),"utf8")).toBe(sourceText.replace('"Reading pipeline"','"relocated edit"'));
 expect(send("load",{directory}).result.sha256).toBe(saved.result.sha256);
},30000);
it("routes compiled catalog/create/save-as lifecycle operations with echoed operations",()=>{
 const registry=JSON.parse(readFileSync(resolve(cwd,"../../tests/fixtures/p2b-qt-generation/trust.json"),"utf8"));
 const sourceText=readFileSync(resolve(cwd,"../../tests/fixtures/p2b-qt-generation/blueprint.json"),"utf8");
 const base={protocolVersion:2,requestId:"p2d-cli",registry};
 const send=(operation:string,payload:object)=>{const result=invoke(JSON.stringify({...base,operation,...payload}));expect(result.status,result.stderr).toBe(0);return JSON.parse(result.stdout);};
 const listed=send("catalog",{});expect(listed).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"catalog",canGenerate:false,result:{status:"catalog",targets:[{targetId:"org.blueprint.qt/widgets",pluginId:"org.blueprint.qt"}]}});expect(listed.result.nodes).toHaveLength(4);
 const created=resolve(temporary,"created-project");mkdirSync(created);
 const createReply=send("create",{directory:created,projectId:"cli-created",projectName:"CLI Created",targetId:"org.blueprint.qt/widgets"});
 expect(createReply).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"create",canGenerate:false,writable:true,result:{status:"loaded"},readResult:{status:"read",semanticValid:true},editTargets:{projectName:"CLI Created",nodes:[]}});
 expect(JSON.parse(readFileSync(resolve(created,"blueprint.json"),"utf8"))).toMatchObject({schemaVersion:2,projectId:"cli-created",projectName:"CLI Created",units:[{id:"main",targetId:"org.blueprint.qt/widgets",pluginId:"org.blueprint.qt"}],nodes:[],edges:[],channels:[],driverBindings:[]});
 const copied=resolve(temporary,"save-as-project");mkdirSync(copied);
 const saveReply=send("save-as",{directory:copied,sourceText});
 expect(saveReply).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"save-as",canGenerate:false,writable:true,result:{status:"loaded",sha256:expect.any(String)},readResult:{status:"read",sourceText}});
 expect(readFileSync(resolve(copied,"blueprint.json"),"utf8")).toBe(sourceText);
 const conflict=send("save-as",{directory:copied,sourceText});expect(conflict.result).toMatchObject({status:"failed",code:"CONFLICT",writeState:"not-written"});
},30000);
