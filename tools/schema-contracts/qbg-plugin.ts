import { join, resolve } from "node:path";
import { Worker } from "node:worker_threads";
import { context, QbgError, usage, type Envelope, type Result } from "./qbg-core.js";
import { publishPluginFiles } from "./qbg-plugin-files.js";
import { checkSamples } from "./qbg-plugin-samples.js";
import { scaffold } from "./qbg-plugin-scaffold.js";
import { checkDescriptor } from "./qbg-plugin-validation.js";
import { creationOptions } from "./qbg-plugin-wizard.js";
import type { CheckRequest, CheckResponse } from "./qbg-plugin-worker.js";

interface Options {
  id?: string; name?: string; version?: string; type?: string;
  trust?: string; out?: string; json?: boolean;
  "non-interactive"?: boolean; "dry-run"?: boolean;
}

// Ajv compilation and evaluation of third-party schemas can be synchronous.
// Bound that work separately from the process that owns the file transaction.
async function isolatedCheck(request: CheckRequest): Promise<CheckResponse> {
  const worker = new Worker(new URL("./qbg-plugin-worker.js", import.meta.url), {
    workerData: request, resourceLimits: { maxOldGenerationSizeMb: 256 },
  });
  const interrupted = () => new QbgError(5, "PLUGIN_CHECK_LIMIT",
    "Plugin check interrupted. Simplify the property schemas and reduce the sample size.");
  let timer: NodeJS.Timeout | undefined;
  try {
    return await new Promise<CheckResponse>((accept, reject) => {
      timer = setTimeout(() => reject(interrupted()), 30_000);
      worker.once("message", accept);
      worker.once("error", (e: NodeJS.ErrnoException) =>
        reject(e.code === "ERR_WORKER_OUT_OF_MEMORY" ? interrupted() : e));
      worker.once("exit", () => reject(interrupted()));
    });
  } finally {
    clearTimeout(timer);
    await worker.terminate();
  }
}

export async function pluginCommand(command: string, dir: string | undefined, options: Options):
    Promise<Result | { failure: Envelope }> {
  const dryRun = !!options["dry-run"];
  if (command === "plugins create") {
    const input = await creationOptions({ ...options, dir, nonInteractive: options["non-interactive"] });
    const files = scaffold(input);
    const directory = resolve(input.dir);
    // Check our generated contract and both cases before publishing anything.
    const plugin = checkDescriptor(files["plugin.json"], join(directory, "plugin.json"), await context(undefined));
    checkSamples(plugin, files["tests.json"]);
    await publishPluginFiles(input.dir, files, dryRun);
    return { data: {
      directory, pluginId: input.id, version: input.version, name: input.name, type: input.type,
      dryRun, files: Object.keys(files), sha256: plugin.sha256, trusted: false,
    } };
  }

  if (!dir) return usage("Provide a plugin directory.");
  if (command === "plugins pack" && !options.out) return usage("Expected qbg plugins pack DIR --out OUTPUT_DIR");
  const reply = await isolatedCheck({ command, dir, trust: options.trust, out: options.out, dryRun });
  if ("failure" in reply) return reply;
  if (reply.files && command === "plugins pack" && options.out)
    await publishPluginFiles(options.out, reply.files, dryRun, "pack");
  return reply.result;
}
