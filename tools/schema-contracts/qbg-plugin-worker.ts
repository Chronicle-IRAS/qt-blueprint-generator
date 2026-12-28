import { join } from "node:path";
import { parentPort, workerData } from "node:worker_threads";
import { context, failure, QbgError, readText, type Envelope, type Result } from "./qbg-core.js";
import { doctorPlugin } from "./qbg-plugin-doctor.js";
import { preparePluginPack } from "./qbg-plugin-pack.js";
import { checkSamples } from "./qbg-plugin-samples.js";
import { checkPlugin } from "./qbg-plugin-validation.js";

export interface CheckRequest {
  command: string; dir: string; trust?: string; out?: string; dryRun: boolean;
}

export type CheckResponse =
  | { result: Result; files?: Record<string, Uint8Array> }
  | { failure: Envelope };

// Read only. This worker loads declarative JSON and never imports plugin code.
async function check({ command, dir, trust, out, dryRun }: CheckRequest): Promise<CheckResponse> {
  if (command === "plugins doctor") return { result: await doctorPlugin(dir, trust) };
  const plugin = await checkPlugin(dir, await context(trust));
  const { file, descriptor, sha256, trusted } = plugin;
  const { pluginId, version, dependencies } = descriptor.manifest;
  const summary = {
    file, pluginId, version, sha256, trusted, nodes: descriptor.nodeDefinitions.length,
    dependencies: dependencies.map(({ pluginId, version }) => ({ pluginId, version })),
  };
  if (command === "plugins validate") return { result: { data: summary } };
  if (command === "plugins test") {
    const text = await readText(join(plugin.directory, "tests.json"), 4);
    return { result: { data: { ...summary, ...checkSamples(plugin, text) } } };
  }
  if (command === "plugins pack" && out) {
    const { data, files } = await preparePluginPack(plugin, out, dryRun);
    return { result: { data }, files };
  }
  throw new QbgError(2, "USAGE", "Unknown plugin check.");
}

const request: CheckRequest = workerData;
try {
  parentPort!.postMessage(await check(request));
} catch (e) {
  // Bound diagnostics before cloning, preserving the original count and hints.
  const response: CheckResponse = { failure: failure(request.command, e) };
  parentPort!.postMessage(response);
}
