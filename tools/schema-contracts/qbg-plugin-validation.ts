import { createHash } from "node:crypto";
import { dirname, join } from "node:path";
import { isDeepStrictEqual } from "node:util";
import type { PluginDescriptor } from "./plugin-descriptors.js";
import { PluginRegistry } from "./plugin-registry.js";
import { checkedJson, QbgError, readText, type Context } from "./qbg-core.js";
import { pluginDirectory } from "./qbg-plugin-files.js";
import type { Diagnostic } from "./semantic-validator.js";

export interface CheckedPlugin {
  directory: string;
  file: string;
  text: string;
  sha256: string;
  descriptor: PluginDescriptor;
  registry: PluginRegistry;
  trusted: boolean;
}

const hints: Record<string, string> = {
  DESCRIPTOR_STRUCTURE: "Check this field against schemas/plugin-descriptor-v1.schema.json.",
  DESCRIPTOR_DUPLICATE: "Choose a unique ID or remove the duplicate declaration.",
  DESCRIPTOR_OWNER: "Use the plugin's own manifest.pluginId as the namespace before '/'.",
  DESCRIPTOR_API_UNSUPPORTED: "Set manifest.pluginApiVersion to 1.0-draft.",
  DESCRIPTOR_BLUEPRINT_UNSUPPORTED: "Include 2 in manifest.supportedBlueprintSchemas.",
  DESCRIPTOR_REFERENCE: "Declare the referenced ID and version locally or provide its verified provider via --trust.",
  DEPENDENCY_MISSING: "Pass an independent --trust bundle containing the required descriptor and lock.",
  DEPENDENCY_VERSION: "Match the exact version in the dependency's verified manifest.",
  DEPENDENCY_UNDECLARED: "Add the provider's pluginId and exact version to manifest.dependencies.",
  DEPENDENCY_CYCLE: "Remove the self-reference or break the dependency cycle.",
  MANIFEST_DECLARATIONS: "Match manifest.nodeTypes and manifest.targets to the supplied definitions.",
  PORT_LIMITS: "Use minConnections no greater than maxConnections.",
  PROPERTY_SCHEMA_INVALID: "Use a strict synchronous Draft 2020-12 schema with local references.",
  TARGET_SUPPORT_MISMATCH: "Check supportedTargets and the target's supportedNodeDefinitions in both directions.",
  DESCRIPTOR_LOCK_MISMATCH: "Verify the original plugin.json bytes and the independently supplied SHA-256 pin.",
};

function problem(file: string, d: Diagnostic, path = d.path) {
  let hint = hints[d.code] ?? "Check the plugin descriptor and its dependencies.";
  if (d.code === "DESCRIPTOR_STRUCTURE" && path.endsWith("/pluginId"))
    hint = "Use a non-empty plugin ID without '/', '@' or whitespace.";
  if (path.endsWith("/direction")) hint = "Use 'in' or 'out'.";
  return { ...d, file, path, hint };
}

// Registry reports one type error per port in declaration order, all at the
// enclosing array. Recover their source positions once, including repeated IDs.
function portLocations(descriptor: PluginDescriptor, ctx: Context) {
  const available = new Set(descriptor.types.map(t => t.typeId));
  const dependencies = new Set(descriptor.manifest.dependencies.map(dep => dep.pluginId));
  for (const { pluginId, declaration } of ctx.registry.snapshot().types)
    if (dependencies.has(pluginId)) available.add(declaration.typeId);
  const locations = new Map<string, string[]>();
  descriptor.nodeDefinitions.forEach((node, i) => {
    const path = "/nodeDefinitions/" + i + "/ports";
    const issues: string[] = [];
    for (let j = node.ports.length - 1; j >= 0; j--)
      if (!available.has(node.ports[j].typeId)) issues.push(path + "/" + j + "/typeId");
    if (issues.length) locations.set(path, issues);
  });
  return locations;
}

// Registry diagnostics describe a collection. The candidate is always first,
// so report pointers into its actual file instead of the temporary bundle.
function location(d: Diagnostic, ports?: Map<string, string[]>): string {
  if (d.code === "DEPENDENCY_CYCLE") return "/manifest/dependencies";
  if (!/^\/descriptors\/0(?:\/|$)/.test(d.path)) return "";
  const path = d.path.slice("/descriptors/0".length);
  if (d.code === "DESCRIPTOR_STRUCTURE") {
    const missing = /required property '([^']+)'/.exec(d.message);
    return missing ? path + "/" + missing[1] : path;
  }
  if (d.code === "DEPENDENCY_MISSING") return path + "/pluginId";
  if (d.code === "DEPENDENCY_VERSION") return path + "/version";
  if (d.code === "DESCRIPTOR_DUPLICATE") {
    if (/\/ports\/\d+$/.test(path)) return path + "/id";
    if (/^\/manifest\/dependencies\/\d+$/.test(path)) return path + "/pluginId";
    if (/^\/bridges\/\d+$/.test(path)) return path + "/version";
  }
  if (d.code === "DESCRIPTOR_OWNER" || d.code === "DESCRIPTOR_DUPLICATE") {
    if (/^\/targets\/\d+$/.test(path)) return path + "/targetId";
    if (/^\/(types|nodeDefinitions)\/\d+$/.test(path)) return path + "/typeId";
  }
  return ports?.get(path)?.pop() ?? path;
}

function inputError(error: unknown, file: string): never {
  const e = error instanceof QbgError ? error :
    new QbgError(3, (error as NodeJS.ErrnoException).code ?? "READ_FAILED", "Cannot read plugin.json");
  const hint = e.exitCode === 4 ? "Supply a UTF-8 JSON object without a BOM, duplicate keys or trailing commas."
    : "Choose an accessible directory containing a regular, unlinked plugin.json.";
  const diagnostic = { code: e.code, severity: "error" as const, message: e.message, path: "", file, hint };
  throw new QbgError(e.exitCode, e.code, e.message, [diagnostic], { file });
}

export function checkDescriptor(text: string, file: string, ctx: Context): CheckedPlugin {
  let value: unknown;
  try { value = checkedJson(text, 4); }
  catch (error) { inputError(error, file); }

  const sha256 = createHash("sha256").update(text).digest("hex");
  // The schema gate in register() runs before lock validation. This provisional
  // pin is only for the isolated check and never becomes an external authority.
  const manifest = (value as Partial<PluginDescriptor> | null)?.manifest;
  const pluginId = manifest?.pluginId ?? "";
  const pin = { pluginId, package: manifest?.package ?? "", version: manifest?.version ?? "",
    pluginApiVersion: manifest?.pluginApiVersion ?? "", sha256 };
  const existing = ctx.registry.getPlugin(pluginId);
  const providers = ctx.registry.snapshot().plugins.filter(p => p !== existing);
  const registry = new PluginRegistry();
  const { diagnostics } = registry.register([value, ...providers.map(p => p.descriptor)], [pin, ...providers.map(p => p.lock)]);
  const data = { file, pluginId, version: pin.version, sha256 };
  const structural = diagnostics.some(d => d.code === "DESCRIPTOR_STRUCTURE" || d.code === "REGISTRY_INPUT_INVALID");
  if (!structural && existing) {
    const identical = isDeepStrictEqual(value, existing.descriptor);
    if (!identical || existing.lock.sha256 !== sha256) {
      const code = identical ? "DESCRIPTOR_LOCK_MISMATCH" : "DESCRIPTOR_DUPLICATE";
      const message = identical ? "The file digest differs from the trusted lock." : "This plugin ID already has a different trusted declaration.";
      const d = problem(file, { code, severity: "error", message, path: "/manifest/pluginId", pluginId });
      throw new QbgError(5, code, message, [d], data);
    }
  }
  if (diagnostics.length) {
    const ports = diagnostics.some(d => d.path.endsWith("/ports") &&
      (d.code === "DESCRIPTOR_REFERENCE" || d.code === "DEPENDENCY_UNDECLARED"))
      ? portLocations(value as PluginDescriptor, ctx) : undefined;
    const details = diagnostics.map(d => problem(file, d, location(d, ports)));
    throw new QbgError(structural ? 4 : 5, details[0].code, details[0].message, details, structural ? { file } : data);
  }
  return { directory: dirname(file), file, text, sha256, descriptor: registry.getPlugin(pluginId)!.descriptor,
    registry, trusted: existing !== undefined };
}

export async function checkPlugin(directory: string, ctx: Context): Promise<CheckedPlugin> {
  const file = join(await pluginDirectory(directory), "plugin.json");
  let text: string;
  try { text = await readText(file, 4); }
  catch (error) { inputError(error, file); }
  return checkDescriptor(text, file, ctx);
}
