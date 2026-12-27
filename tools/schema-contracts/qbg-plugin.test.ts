import { afterEach, expect, it, vi } from "vitest";
import { pluginCommand } from "./qbg-plugin.js";
import { run } from "./qbg.js";

const probe = vi.hoisted(() => ({ terminate: vi.fn(), publish: vi.fn(), mode: "timeout" }));
vi.mock("./qbg-plugin-files.js", () => ({ publishPluginFiles: probe.publish }));
vi.mock("node:worker_threads", async () => {
  const { EventEmitter } = await import("node:events");
  class Worker extends EventEmitter {
    terminate = probe.terminate;
    constructor() {
      super();
      queueMicrotask(() => {
        if (probe.mode === "exit") this.emit("exit", 1);
        if (probe.mode === "memory") this.emit("error", Object.assign(new Error(), { code: "ERR_WORKER_OUT_OF_MEMORY" }));
        if (probe.mode === "pack") this.emit("message", {
          result: { data: { dryRun: false } }, files: { "checked.tar.gz": new Uint8Array([1]) },
        });
      });
    }
  }
  return { Worker };
});

afterEach(() => {
  vi.useRealTimers();
  vi.clearAllMocks();
});

it.each(["timeout", "memory", "exit"])("stops an interrupted check (%s) without publishing files", async mode => {
  probe.mode = mode;
  vi.useFakeTimers({ toFake: ["setTimeout", "clearTimeout"] });
  const reply = pluginCommand("plugins pack", "demo", { out: "dist" });
  const rejected = expect(reply).rejects.toMatchObject({ exitCode: 5, code: "PLUGIN_CHECK_LIMIT" });
  await vi.advanceTimersByTimeAsync(30_000);
  await rejected;
  expect(probe.terminate).toHaveBeenCalledOnce();
  expect(probe.publish).not.toHaveBeenCalled();
  expect(vi.getTimerCount()).toBe(0);
});

it("publishes only the checked archive after shutting the worker down", async () => {
  probe.mode = "pack";
  await pluginCommand("plugins pack", "demo", { out: "dist" });
  expect(probe.terminate).toHaveBeenCalledBefore(probe.publish);
  expect(probe.publish).toHaveBeenCalledWith("dist", { "checked.tar.gz": new Uint8Array([1]) }, false, "pack");
});

it("advertises the offline workflow and rejects invalid combinations before dispatch", async () => {
  for (const args of [["plugins"], ["plugins", "--help"], ["plugins", "create", "-h"], ["guide", "--json"]]) {
    const reply = await run(args);
    expect(reply.ok).toBe(true);
    for (const op of ["create", "doctor", "validate", "test", "pack"])
      expect(reply.data).toMatchObject({ text: expect.stringContaining("qbg plugins " + op) });
  }
  for (const args of [
    ["create", "demo", "--id", "one", "--id", "two"], ["create", "demo", "--trust", "trust.json"],
    ["create", "demo", "other"], ["pack", "demo"], ["test", "demo", "--dry-run"],
    ["doctor"], ["validate", "demo", "--out", "out"], ["test", "demo", "--non-interactive"],
  ]) expect(await run(["plugins", ...args, "--json"])).toMatchObject({ ok: false, exitCode: 2 });
  expect(probe.terminate).not.toHaveBeenCalled();
  expect(probe.publish).not.toHaveBeenCalled();
});
