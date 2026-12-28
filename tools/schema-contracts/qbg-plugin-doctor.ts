import { dirname, join } from "node:path";
import { context, failure, QbgError, readText, type Context, type Result } from "./qbg-core.js";
import { pluginDirectory } from "./qbg-plugin-files.js";
import { checkPlugin } from "./qbg-plugin-validation.js";
import { QBG_VERSION } from "./qbg-version.js";

const directoryHelp = "Choose an existing local directory containing a regular, unlinked plugin.json.";
const trustHelp = "Check --trust FILE for readable, independently verified descriptors and matching trustedLocks.";
const dependencyHelp = "Supply the exact dependency versions in a verified --trust FILE and retry.";
const contractHelp = "Correct the reported fields in plugin.json and rerun qbg plugins validate DIR.";

function problem(reason: unknown, file: string, hint: string) {
  const reply = failure("plugins doctor", reason);
  const details = reason instanceof QbgError && reason.diagnostics.length ? reason.diagnostics : reply.diagnostics;
  return { exitCode: reply.exitCode, ...reply.error!, diagnostics: details.map(d => ({ file, hint, ...d })) };
}

type Status = "passed" | "failed" | "skipped";
type Checks = Record<"directory" | "trust" | "contract" | "dependencies", Status>;

export async function doctorPlugin(dir: string, trust?: string): Promise<Result> {
  const checks: Checks = { directory: "skipped", trust: "skipped", contract: "skipped", dependencies: "skipped" };
  const report = { cliVersion: QBG_VERSION, directory: dir, trust: trust ?? "builtin", trusted: null, checks };
  let ctx: Context;
  try {
    ctx = await context(trust);
    checks.trust = "passed";
    report.trust = ctx.trust;
  } catch (reason) {
    // Do not substitute a different authority. We can still check whether the
    // directory and descriptor are readable independently of that catalog.
    checks.trust = "failed";
    const issue = problem(reason, report.trust, trustHelp);
    const diagnostics = [...issue.diagnostics];
    const nextSteps = [trustHelp];
    let file: string | undefined;
    try {
      report.directory = await pluginDirectory(dir);
      file = join(report.directory, "plugin.json");
      await readText(file, 4);
      checks.directory = "passed";
    } catch (e) {
      checks.directory = "failed";
      // Keep both failures visible even when the catalog exceeds the diagnostic limit.
      diagnostics.splice(1, 0, ...problem(e, file ?? dir, directoryHelp).diagnostics);
      nextSteps.push(directoryHelp);
    }
    throw new QbgError(issue.exitCode, issue.code, issue.message, diagnostics, { ...report, file, nextSteps });
  }

  let plugin;
  try {
    plugin = await checkPlugin(dir, ctx);
  } catch (reason) {
    const meta = reason instanceof QbgError ? reason.data as Record<string, unknown> | null : null;
    const file = typeof meta?.file === "string" ? meta.file : undefined;
    if (file) report.directory = dirname(file);
    const unreadable = !(reason instanceof QbgError) || [3, 6].includes(reason.exitCode);
    checks.directory = unreadable ? "failed" : "passed";
    if (!unreadable) checks.contract = "failed";
    const dependencies = reason instanceof QbgError && reason.diagnostics.some(d =>
      d.code.startsWith("DEPENDENCY_") || d.path.startsWith("/manifest/dependencies"));
    if (dependencies) checks.dependencies = "failed";
    const hint = unreadable ? directoryHelp : dependencies ? dependencyHelp : contractHelp;
    const issue = problem(reason, file ?? dir, hint);
    const nextSteps = [...new Set(issue.diagnostics.map(d => d.hint))].slice(0, 3);
    throw new QbgError(issue.exitCode, issue.code, issue.message, issue.diagnostics, {
      ...report, file, pluginId: meta?.pluginId, version: meta?.version, sha256: meta?.sha256, nextSteps,
    });
  }

  checks.directory = checks.contract = checks.dependencies = "passed";
  const { directory, file, trusted, sha256, descriptor: { descriptorVersion, manifest } } = plugin;
  const { pluginId, version, pluginApiVersion, supportedBlueprintSchemas } = manifest;
  const authority = trust === undefined ? "" : " --trust FILE";
  return { data: {
    ...report, directory, file, pluginId, version, sha256, trusted,
    compatibility: { descriptorVersion, pluginApiVersion, supportedBlueprintSchemas },
    dependencies: manifest.dependencies.map(({ pluginId, version }) => ({ pluginId, version })),
    nextSteps: [
      "Run qbg plugins test DIR" + authority + ".",
      trusted
        ? "Confirm the registered ports with qbg plugins describe PLUGIN_ID" + authority + "."
        : "To use this plugin, independently review the descriptor and its digest before selecting a matching --trust FILE.",
    ],
  } };
}
