import { basename, dirname, join } from "node:path";
import { handleCompileRequest } from "./blueprint-compile.js";
import { localPath, QbgError, usage, type Context, type Result, type Source } from "./qbg-core.js";
import { validate } from "./qbg-inspect.js";
import { renderQt } from "./qbg-codegen.js";
import { writeOutput } from "./qbg-compile-output.js";

export function resolveCompileOutput(file: string, output?: string): string {
  if (output !== undefined) return localPath(output);
  const project = dirname(file);
  const root = dirname(project);
  if (basename(file) !== "blueprint.json" || !["blueprint", "project"].includes(basename(project))
      || dirname(root) === root)
    usage("Pass -o <dir> outside the blueprint directory when compiling a standalone file.");
  return localPath(join(root, "generated"));
}

export async function compile(ctx: Context, source: Source, options: {
  output?: string; dryRun: boolean;
}): Promise<Result> {
  const reply = handleCompileRequest({
    protocolVersion: 2, requestId: "qbg", operation: "compile",
    sourceText: source.sourceText, expectedSha256: source.sha256, registry: ctx.bundle,
  });
  if (!reply.canGenerate) {
    const { code, message, diagnostics } = reply.result;
    if (code === "SOURCE_DIGEST_MISMATCH") throw new QbgError(6, code, message, diagnostics);
    // Give schema and semantic failures the same locations and exit codes as
    // qbg validate. Reserve 7 for the trusted compiler and target adapter.
    validate(ctx, source);
    throw new QbgError(7, code, message, diagnostics);
  }
  const { targetIR, documentSha256, unitIrSha256 } = reply.result;
  const { unitId, targetId, body } = targetIR;
  const output = resolveCompileOutput(source.file, options.output);
  const { data } = await writeOutput(source, output, renderQt(targetIR), options.dryRun);
  return { data: {
    ...data,
    sha256: documentSha256, unitIrSha256, unitId, targetId,
    runtimeModel: body.runtimeModel, steps: body.executionSteps.length, hasUiPage: body.hasUiPage,
    buildTarget: "generated_app", scaffold: true,
  } };
}
