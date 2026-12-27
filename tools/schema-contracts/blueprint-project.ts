// Standalone Blueprint v2 project lifecycle operations: trusted catalog,
// safe new-project creation and lossless Save As. These operations never
// serialize an existing document: create builds a minimal empty single-unit
// document and both writes delegate to the preserving Store transaction.
import path from "node:path";
import { PluginRegistry, type RegistrySnapshot } from "./plugin-registry.js";
import {
  saveBlueprintDocument,
  type BlueprintDocumentSaveResult,
} from "./blueprint-document-store.js";
import type { BlueprintDocumentReadResult } from "./blueprint-document-reader.js";
import { blueprintEditTargets, type BlueprintEditTargets } from "./blueprint-document-editor.js";
import { SOURCE_LIMIT } from "./blueprint-reader-protocol.js";
import type { Diagnostic } from "./semantic-validator.js";

export const DEFAULT_UNIT_ID = "main";

export interface BlueprintProjectTarget {
  readonly targetId: string;
  readonly pluginId: string;
}
export interface BlueprintProjectNode {
  readonly typeId: string;
  readonly displayName: string;
  readonly category: string;
  readonly pluginId: string;
  readonly supportedTargets: readonly string[];
}
export interface BlueprintProjectCatalog {
  readonly status: "catalog";
  readonly targets: readonly BlueprintProjectTarget[];
  readonly nodes: readonly BlueprintProjectNode[];
}

type ReadDocument = Extract<BlueprintDocumentReadResult, { status: "read" }>;

export interface BlueprintProjectLoadedResult {
  readonly status: "loaded";
  readonly readResult: ReadDocument;
  readonly sha256: string;
  readonly canGenerate: false;
}
export interface BlueprintProjectFailureResult {
  readonly status: "failed";
  readonly code: string;
  readonly message: string;
  readonly diagnostics: readonly Diagnostic[];
  readonly writeState: "not-written" | "committed-unverified";
  readonly canGenerate: false;
  readonly readResult?: BlueprintDocumentReadResult;
  readonly cleanupFailed?: true;
  readonly retainedTempPath?: string;
}
export type BlueprintProjectResult = BlueprintProjectLoadedResult | BlueprintProjectFailureResult;

export interface BlueprintProjectReply {
  readonly protocolVersion: 2;
  readonly requestId: string;
  readonly operation: string;
  readonly canGenerate: false;
  readonly result: BlueprintProjectCatalog | BlueprintProjectLoadedResult | BlueprintProjectFailureResult;
  readonly readResult?: BlueprintDocumentReadResult;
  readonly editTargets?: BlueprintEditTargets;
  readonly writable?: boolean;
  readonly readOnlyReason?: string;
}

const diagnostic = (code: string, message: string, location = "/request"): Diagnostic => ({
  code,
  severity: "error",
  message,
  path: location,
});

function failure(
  code: string,
  message: string,
  options: {
    diagnostics?: readonly Diagnostic[];
    writeState?: "not-written" | "committed-unverified";
    readResult?: BlueprintDocumentReadResult;
    cleanupFailed?: true;
    retainedTempPath?: string;
  } = {},
): BlueprintProjectFailureResult {
  const diagnostics = options.diagnostics?.length
    ? options.diagnostics
    : options.readResult?.diagnostics?.length
      ? options.readResult.diagnostics
      : [diagnostic(code, message)];
  return Object.freeze({
    status: "failed",
    code,
    message,
    diagnostics,
    writeState: options.writeState ?? "not-written",
    canGenerate: false,
    ...(options.readResult ? { readResult: options.readResult } : {}),
    ...(options.cleanupFailed ? { cleanupFailed: true as const } : {}),
    ...(options.retainedTempPath ? { retainedTempPath: options.retainedTempPath } : {}),
  });
}

function usableSnapshot(registry: PluginRegistry): RegistrySnapshot | undefined {
  try {
    if (!registry || typeof registry.snapshot !== "function") return undefined;
    const snapshot = registry.snapshot();
    return snapshot && Array.isArray(snapshot.plugins) ? snapshot : undefined;
  } catch {
    return undefined;
  }
}

function fromSaveResult(result: BlueprintDocumentSaveResult): BlueprintProjectResult {
  if (result.status === "saved") {
    return Object.freeze({
      status: "loaded" as const,
      readResult: result.readResult,
      sha256: result.sha256,
      canGenerate: false as const,
    });
  }
  return failure(result.code, result.message, {
    ...(result.readResult ? { readResult: result.readResult } : {}),
    ...(result.readResult ? { diagnostics: result.readResult.diagnostics } : {}),
    writeState: result.writeState,
    ...(result.cleanupFailed ? { cleanupFailed: true as const } : {}),
    ...(result.retainedTempPath ? { retainedTempPath: result.retainedTempPath } : {}),
  });
}

/**
 * Static catalog of trusted Registry declarations. Only static-port node
 * definitions and trusted targets are exposed; no declaration is inferred from
 * a document and nothing is installed or executed.
 */
export function catalog(registry: PluginRegistry): BlueprintProjectCatalog {
  const snapshot = usableSnapshot(registry);
  if (!snapshot) {
    return Object.freeze({ status: "catalog" as const, targets: Object.freeze([]), nodes: Object.freeze([]) });
  }
  const targets = snapshot.targets.map(({ pluginId, declaration }) => ({
    targetId: declaration.targetId,
    pluginId,
  }));
  const staticNodes = snapshot.nodes.filter(({ declaration }) => declaration.portMode === "static");
  const typeIdCounts = new Map<string, number>();
  for (const { declaration } of staticNodes) {
    typeIdCounts.set(declaration.typeId, (typeIdCounts.get(declaration.typeId) ?? 0) + 1);
  }
  const nodes: BlueprintProjectNode[] = [];
  for (const { pluginId, declaration } of staticNodes) {
    // Ambiguous typeId declarations (for example multiple definition versions)
    // cannot be chosen unambiguously by a catalog entry, so they are omitted.
    if (typeIdCounts.get(declaration.typeId) !== 1) continue;
    nodes.push({
      typeId: declaration.typeId,
      displayName: declaration.title,
      category: pluginId,
      pluginId,
      supportedTargets: Object.freeze([...declaration.supportedTargets]),
    });
  }
  return Object.freeze({
    status: "catalog" as const,
    targets: Object.freeze(targets),
    nodes: Object.freeze(nodes),
  });
}

/** Creates a minimal, semantically valid single-unit document in an empty directory. */
export async function create(
  directory: string,
  projectId: string,
  projectName: string,
  targetId: string,
  registry: PluginRegistry,
): Promise<BlueprintProjectResult> {
  if (typeof directory !== "string" || typeof projectId !== "string" ||
      typeof projectName !== "string" || typeof targetId !== "string") {
    return failure("INVALID_REQUEST", "Directory, project ID, project name and target ID must be strings");
  }
  if (!projectId.trim()) return failure("INVALID_REQUEST", "Project ID must be non-empty", { diagnostics: [diagnostic("INVALID_REQUEST", "Project ID must be non-empty", "/projectId")] });
  if (!projectName.trim()) return failure("INVALID_REQUEST", "Project name must be non-empty", {
    diagnostics: [diagnostic("INVALID_REQUEST", "Project name must be non-empty", "/projectName")],
  });
  if (!targetId.trim()) return failure("TARGET_UNAVAILABLE", "A trusted target ID is required", { diagnostics: [diagnostic("TARGET_UNAVAILABLE", "A trusted target ID is required", "/targetId")] });
  const snapshot = usableSnapshot(registry);
  if (!snapshot) return failure("REGISTRY_INVALID", "A valid Registry is required");
  const target = snapshot.targets.find(entry => entry.declaration.targetId === targetId);
  if (!target) {
    return failure("TARGET_UNAVAILABLE", "Target is not provided by the trusted Registry", {
      diagnostics: [diagnostic("TARGET_UNAVAILABLE", "Target is not provided by the trusted Registry", "/targetId")],
    });
  }
  // Seed every independent validated lock from the Registry snapshot. The target
  // provider must have an exact trusted lock entry.
  const pluginLocks = snapshot.context.pluginLocks.map(lock => ({
    pluginId: lock.pluginId,
    package: lock.package,
    version: lock.version,
    sha256: lock.sha256,
    pluginApiVersion: lock.pluginApiVersion,
  }));
  if (!snapshot.plugins.some(entry => entry.descriptor.manifest.pluginId === target.pluginId) ||
      !pluginLocks.some(lock => lock.pluginId === target.pluginId)) {
    return failure("REGISTRY_INVALID", "Target provider has no exact trusted lock");
  }
  const document = {
    schemaVersion: 2,
    projectId,
    projectName,
    pluginLocks,
    units: [{ id: DEFAULT_UNIT_ID, targetId, pluginId: target.pluginId, settings: {} }],
    nodes: [],
    edges: [],
    channels: [],
    driverBindings: [],
    extensions: {},
  };
  const sourceText = JSON.stringify(document, null, 2) + "\n";
  if (Buffer.byteLength(sourceText, "utf8") > SOURCE_LIMIT) {
    return failure("SOURCE_TOO_LARGE", "Generated Blueprint source exceeds 8 MiB");
  }
  const saved = await saveBlueprintDocument({
    directory,
    sourceText,
    mode: "create",
    expectedRegistrySnapshot: snapshot,
  }, registry);
  return fromSaveResult(saved);
}

export const createProject = create;

/** Saves accepted lossless source text to a new empty standalone directory. */
export async function saveAs(
  directory: string,
  sourceText: string,
  registry: PluginRegistry,
): Promise<BlueprintProjectResult> {
  if (typeof directory !== "string" || typeof sourceText !== "string") {
    return failure("INVALID_REQUEST", "Directory and lossless source text are required");
  }
  if (Buffer.byteLength(sourceText, "utf8") > SOURCE_LIMIT) {
    return failure("SOURCE_TOO_LARGE", "Blueprint source exceeds 8 MiB");
  }
  const snapshot = usableSnapshot(registry);
  if (!snapshot) return failure("REGISTRY_INVALID", "A valid Registry is required");
  const saved = await saveBlueprintDocument({
    directory,
    sourceText,
    mode: "save-as",
    expectedRegistrySnapshot: snapshot,
  }, registry);
  return fromSaveResult(saved);
}

export const saveAsProject = saveAs;

const isObject = (value: unknown): value is Record<string, unknown> =>
  value !== null && typeof value === "object" && !Array.isArray(value);

function projectReply(
  envelope: { protocolVersion: 2; requestId: string; operation: string; canGenerate: false },
  result: BlueprintProjectResult,
  registry: PluginRegistry,
): BlueprintProjectReply {
  if (result.status === "loaded") {
    return Object.freeze({
      ...envelope,
      result,
      readResult: result.readResult,
      editTargets: blueprintEditTargets(result.readResult, registry),
      writable: true,
    });
  }
  const reply: {
    protocolVersion: 2; requestId: string; operation: string; canGenerate: false;
    result: BlueprintProjectFailureResult;
    readResult?: BlueprintDocumentReadResult;
    editTargets?: BlueprintEditTargets;
  } = { ...envelope, result };
  if (result.readResult) {
    reply.readResult = result.readResult;
    if (result.readResult.status === "read") {
      reply.editTargets = blueprintEditTargets(result.readResult, registry);
    }
  }
  return Object.freeze(reply);
}

export async function handleBlueprintProjectRequest(input: unknown): Promise<BlueprintProjectReply> {
  const requestId = isObject(input) && typeof input.requestId === "string" ? input.requestId.slice(0, 256) : "";
  const operation = isObject(input) && typeof input.operation === "string" ? input.operation : "";
  const envelope = { protocolVersion: 2 as const, requestId, operation, canGenerate: false as const };
  const error = (code: string, message: string, location = "/request", diagnostics?: readonly Diagnostic[]): BlueprintProjectReply =>
    Object.freeze({
      ...envelope,
      result: failure(code, message, {
        diagnostics: diagnostics ?? [diagnostic(code, message, location)],
      }),
    });
  if (!isObject(input) || input.protocolVersion !== 2 || !requestId || input.requestId !== requestId ||
      !["catalog", "create", "save-as"].includes(operation) || !isObject(input.registry) ||
      !("descriptors" in input.registry) || !("trustedLocks" in input.registry)) {
    return error("PROTOCOL_INVALID", "Expected version 2, request ID, operation and independent registry declarations");
  }
  const registry = new PluginRegistry();
  const registration = registry.register(input.registry.descriptors, input.registry.trustedLocks);
  if (registration.diagnostics.length > 0) {
    return Object.freeze({
      ...envelope,
      result: failure("REGISTRY_INVALID", "Invalid registry declarations", {
        diagnostics: registration.diagnostics,
      }),
    });
  }
  if (operation === "catalog") {
    return Object.freeze({ ...envelope, result: catalog(registry) });
  }
  if (operation === "create") {
    if (typeof input.directory !== "string" || !path.isAbsolute(input.directory)) {
      return error("PROTOCOL_INVALID", "An absolute directory is required", "/directory");
    }
    if (typeof input.projectId !== "string" || !input.projectId.trim()) {
      return error("PROTOCOL_INVALID", "A non-empty project ID is required", "/projectId");
    }
    if (typeof input.projectName !== "string" || !input.projectName.trim()) {
      return error("PROTOCOL_INVALID", "A non-empty project name is required", "/projectName");
    }
    if (typeof input.targetId !== "string" || !input.targetId.trim()) {
      return error("PROTOCOL_INVALID", "A trusted target ID is required", "/targetId");
    }
    const result = await create(input.directory, input.projectId, input.projectName, input.targetId, registry);
    return projectReply(envelope, result, registry);
  }
  if (typeof input.directory !== "string" || !path.isAbsolute(input.directory)) {
    return error("PROTOCOL_INVALID", "An absolute directory is required", "/directory");
  }
  if (typeof input.sourceText !== "string") {
    return error("PROTOCOL_INVALID", "Lossless source text is required", "/sourceText");
  }
  if (Buffer.byteLength(input.sourceText, "utf8") > SOURCE_LIMIT) {
    return error("SOURCE_TOO_LARGE", "Blueprint source exceeds 8 MiB", "/sourceText");
  }
  const result = await saveAs(input.directory, input.sourceText, registry);
  return projectReply(envelope, result, registry);
}
