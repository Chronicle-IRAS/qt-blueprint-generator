import { PassThrough } from "node:stream";
import { expect, it } from "vitest";
import { creationOptions } from "./qbg-plugin-wizard.js";

const required = { dir: "中文 目录", id: "org.example.demo" };
const defaults = { ...required, name: required.id, version: "1.0.0", type: "node" };

function terminal() {
  const stdin = Object.assign(new PassThrough(), {
    isTTY: true, isRaw: false,
    setRawMode(raw: boolean) { this.isRaw = raw; },
  });
  const stdout = Object.assign(new PassThrough(), { isTTY: true });
  const stderr = Object.assign(new PassThrough(), { isTTY: true });
  let prompts = "";
  stderr.on("data", chunk => { prompts += chunk; });
  return { stdin, stdout, stderr, prompts: () => prompts };
}

it.each(["stdin", "stdout", "stderr", "json", "nonInteractive"] as const)(
  "does not read or prompt in parameter mode (%s)", async mode => {
    const tty = terminal();
    const flags = mode === "json" || mode === "nonInteractive" ? { [mode]: true } : {};
    if (mode === "stdin" || mode === "stdout" || mode === "stderr") tty[mode].isTTY = false;
    tty.stdin.write("unrelated input\n");
    for (const missing of [{}, { dir: required.dir }, { id: required.id }, { ...required, id: " " }]) {
      await expect(creationOptions({ ...flags, ...missing }, tty)).rejects.toMatchObject({
        exitCode: 2, code: "USAGE", message: expect.stringContaining("qbg plugins create demo --id org.example.demo"),
      });
    }
    expect(await creationOptions({ ...flags, ...required }, tty)).toEqual(defaults);
    expect(tty.stdin.read().toString()).toBe("unrelated input\n");
    expect(tty.prompts()).toBe("");
    expect(tty.stdout.readableLength).toBe(0);
  },
);

it("reprompts for required answers and accepts defaults with Enter, even on multi-line paste", async () => {
  const tty = terminal();
  let paused = false;
  tty.stdin.once("pause", () => { paused = true; });
  const result = creationOptions({}, tty);
  tty.stdin.write(" \r\n中文 目录\r\n\r\norg.example.demo\r\n\r\n\r\n\r\n");
  expect(await result).toEqual(defaults);
  expect(tty.prompts()).toMatch(/Output directory.*Output directory.*Plugin ID.*Plugin ID.*Plugin name.*1\.0\.0.*node/s);
  expect(tty.stdout.readableLength).toBe(0);
  expect(paused).toBe(true);
  expect(tty.stdin.isRaw).toBe(false);
});

it("asks only for missing values and never mutates explicit arguments", async () => {
  const tty = terminal();
  const supplied = Object.freeze({ ...required, type: "node" });
  const result = creationOptions(supplied, tty);
  tty.stdin.write("示例 名称\r2.3.1\r");
  const complete = { ...supplied, name: "示例 名称", version: "2.3.1" };
  expect(await result).toEqual(complete);
  expect(tty.prompts()).not.toMatch(/Output directory|Extension type/);
  const clean = terminal();
  expect(await creationOptions(complete, clean)).toEqual(complete);
  expect(clean.prompts()).toBe("");
});

it("explains each invalid answer and retries just that field without losing earlier choices", async () => {
  const tty = terminal();
  const result = creationOptions({}, tty);
  tty.stdin.write("中文 目录\rbad/id\rorg.example.demo\rbad\u2028name\r输入组件\r1.0.0-pre.01\r2.3.4\rscript\r\r");
  expect(await result).toEqual({ ...defaults, name: "输入组件", version: "2.3.4" });
  const prompts = tty.prompts();
  expect(prompts.match(/Output directory/g)).toHaveLength(1);
  for (const [label, reason] of [
    ["Plugin ID", "dot-separated"], ["Plugin name", "single-line"],
    ["Version", "semantic version"], ["Extension type", "--type node"],
  ]) {
    const parts = prompts.split(label);
    expect(parts).toHaveLength(3);
    expect(parts[1]).toContain(reason);
  }
  expect(tty.stdout.readableLength).toBe(0);
});

it.each([
  ["id", "bad/id", "PLUGIN_ID_INVALID"], ["name", "two\nlines", "PLUGIN_NAME_INVALID"],
  ["version", "v1", "PLUGIN_VERSION_INVALID"], ["type", "script", "PLUGIN_TYPE_UNSUPPORTED"],
])("rejects an explicit invalid --%s before asking any questions", async (field, value, code) => {
  const tty = terminal();
  const result = creationOptions({ [field]: value }, tty);
  tty.stdin.end();
  await expect(result).rejects.toMatchObject({ exitCode: 2, code });
  expect(tty.prompts()).toBe("");
  expect(tty.stdin.isRaw).toBe(false);
});

it.each(["Ctrl+C", "Ctrl+D", "EOF", "input error", "output error"] as const)(
  "aborts before returning creation options and restores the terminal on %s", async event => {
    const tty = terminal();
    const { stdin, stderr } = tty;
    const listeners = () => [stdin, stderr].map(stream => stream.eventNames().map(key => [key, stream.listenerCount(key)]));
    const before = listeners();
    const pending = creationOptions({ ...defaults, type: undefined }, tty);
    if (event === "input error") stdin.emit("error", new Error("input lost"));
    else if (event === "output error") stderr.emit("error", new Error("output lost"));
    else if (event === "EOF") stdin.end("nod");
    else stdin.write(event === "Ctrl+C" ? "\x03" : "\x04");
    await expect(pending).rejects.toMatchObject(event.endsWith("error")
      ? { exitCode: 3 } : { exitCode: 2, code: "PLUGIN_CREATE_CANCELLED" });
    expect(listeners()).toEqual(before);
    expect(stdin.isRaw).toBe(false);
    expect(tty.stdout.readableLength).toBe(0);
  },
);

it.runIf(process.platform === "win32")("treats Ctrl+Z followed by Enter as EOF, not a default answer", async () => {
  const tty = terminal();
  const pending = creationOptions({ ...defaults, type: undefined }, tty);
  tty.stdin.write("\x1a\r");
  await expect(pending).rejects.toMatchObject({ exitCode: 2, code: "PLUGIN_CREATE_CANCELLED" });
});
