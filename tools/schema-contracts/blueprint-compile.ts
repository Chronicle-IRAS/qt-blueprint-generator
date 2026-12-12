// One-shot, memory-only Blueprint v2 "compile" operation: source text -> CoreGraphIR
// -> UnitCoreIR -> QtTargetIR. Never writes to disk and never executes plugins.
import { createHash } from "node:crypto";
import { TrustedCoreCompiler } from "./trusted-core-compiler.js";
import { QtTargetAdapter, type QtTargetIR } from "./qt-target-adapter.js";
import { PluginRegistry } from "./plugin-registry.js";
import { SOURCE_LIMIT } from "./blueprint-reader-protocol.js";
import type { Diagnostic } from "./semantic-validator.js";

const SHA256 = /^[a-f0-9]{64}$/i;

export interface CompileFailure {
  readonly status: "failed";
  readonly code: string;
  readonly message: string;
  readonly diagnostics: readonly Diagnostic[];
  readonly writeState: "not-written";
  readonly canGenerate: false;
}

export type CompileReply =
  | {
      readonly protocolVersion: 2;
      readonly requestId: string;
      readonly operation: "compile";
      readonly canGenerate: true;
      readonly result: {
        readonly status: "compiled";
        readonly documentSha256: string;
        readonly coreIrSha256: string;
        readonly unitIrSha256: string;
        readonly projectId: string;
        readonly projectName: string;
        readonly targetIR: QtTargetIR;
      };
    }
  | {
      readonly protocolVersion: 2;
      readonly requestId: string;
      readonly operation: "compile";
      readonly canGenerate: false;
      readonly result: CompileFailure;
    };

const isObject = (value: unknown): value is Readonly<Record<string, unknown>> =>
  value !== null && typeof value === "object" && !Array.isArray(value);

function diagnostic(code: string, message: string, path = "/request"): Diagnostic {
  return { code, severity: "error", message, path };
}

function sha256(text: string): string {
  return createHash("sha256").update(text, "utf8").digest("hex");
}

/**
 * Compiles one Unit's schema-v2 source into a Qt Target IR after verifying the
 * exact UTF-8 source digest. A Unit is selected automatically only when the
 * source declares exactly one Unit. This path is memory-only.
 */
export function handleCompileRequest(input: unknown): CompileReply {
  const requestId = isObject(input) && typeof input.requestId === "string" ? input.requestId.slice(0, 256) : "";
  const fail = (code: string, message: string, diagnostics: readonly Diagnostic[] = [diagnostic(code, message)]): CompileReply => ({
    protocolVersion: 2,
    requestId,
    operation: "compile",
    canGenerate: false,
    result: { status: "failed", code, message, diagnostics, writeState: "not-written", canGenerate: false },
  });

  if (!isObject(input) || input.protocolVersion !== 2 || !requestId || input.requestId !== requestId ||
      input.operation !== "compile" || !isObject(input.registry) ||
      !("descriptors" in input.registry) || !("trustedLocks" in input.registry)) {
    return fail("PROTOCOL_INVALID", "Expected version 2, request ID, compile operation and independent registry declarations");
  }
  if (typeof input.sourceText !== "string") {
    return fail("PROTOCOL_INVALID", "Compile requires source text");
  }
  if (typeof input.expectedSha256 !== "string" || !SHA256.test(input.expectedSha256)) {
    return fail("PROTOCOL_INVALID", "A 64-character hex SHA-256 baseline is required");
  }
  if (Buffer.byteLength(input.sourceText, "utf8") > SOURCE_LIMIT) {
    return fail("SOURCE_TOO_LARGE", "Blueprint source exceeds 8 MiB");
  }

  // Verify the exact original UTF-8 digest before touching the registry or lowering.
  const documentSha256 = sha256(input.sourceText);
  if (documentSha256 !== input.expectedSha256.toLowerCase()) {
    return fail("SOURCE_DIGEST_MISMATCH", "Source text SHA-256 does not match expectedSha256");
  }

  const registry = new PluginRegistry();
  const registration = registry.register(input.registry.descriptors, input.registry.trustedLocks);
  if (registration.diagnostics.length) {
    return fail("REGISTRY_INVALID", "Invalid registry declarations", registration.diagnostics);
  }

  const normalized = TrustedCoreCompiler.normalize(input.sourceText, registry);
  if (!normalized.ok) {
    return fail(normalized.diagnostics[0].code, normalized.diagnostics[0].message, normalized.diagnostics);
  }
  const core = normalized.value;
  if (core.units.length !== 1) {
    return fail(
      "UNIT_SELECTION_UNSUPPORTED",
      core.units.length === 0
        ? "Compile requires exactly one Unit; none declared"
        : `Compile selects a Unit automatically only when exactly one is declared (found ${core.units.length})`,
    );
  }

  const projected = TrustedCoreCompiler.project(core, core.units[0].id);
  if (!projected.ok) {
    return fail(projected.diagnostics[0].code, projected.diagnostics[0].message, projected.diagnostics);
  }
  const lowered = QtTargetAdapter.lower(projected.value);
  if (!lowered.ok) {
    return fail(lowered.diagnostics[0].code, lowered.diagnostics[0].message, lowered.diagnostics);
  }

  // projectName is document-level presentation metadata: it is excluded from
  // CoreGraphIR, so read it from the already-validated source document.
  let projectName = "";
  try {
    const parsed: unknown = JSON.parse(input.sourceText);
    if (isObject(parsed) && typeof parsed.projectName === "string") {
      projectName = parsed.projectName;
    }
  } catch {
    return fail("JSON_PARSE_ERROR", "Invalid JSON text");
  }

  return {
    protocolVersion: 2,
    requestId,
    operation: "compile",
    canGenerate: true,
    result: {
      status: "compiled",
      documentSha256,
      coreIrSha256: core.coreIrSha256,
      unitIrSha256: projected.value.unitIrSha256,
      projectId: core.projectId,
      projectName,
      targetIR: lowered.value,
    },
  };
}
