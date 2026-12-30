import { Ajv } from "ajv";
import { AgentError, type Arguments, type Tool } from "../contracts.ts";
import type { ProposalStore } from "../patches/index.ts";
import { checkCancelled, type Workspace } from "../workspace/index.ts";

function object(properties: Arguments, required: string[] = []) {
  return { type: "object", properties, required, additionalProperties: false };
}

const path = {
  type: "string", minLength: 1, maxLength: 2048, pattern: "(^|/)blueprint\\.json$",
  description: "Workspace-relative blueprint.json. Omit to discover the project at the workspace root.",
};
const offset = { type: "integer", minimum: 0, maximum: 262144 };
const id = { type: "string", minLength: 1, maxLength: 256 };
const text = { type: "string", maxLength: 4096 };
const endpoint = object({ nodeId: id, portId: id }, ["nodeId", "portId"]);
const operations = {
  type: "array", minItems: 1, maxItems: 16,
  items: object({
    kind: { type: "string", enum: [
      "project-name", "node-property", "port-name", "add-node", "remove-node",
      "add-edge", "update-edge", "remove-edge", "add-port", "update-port", "remove-port",
    ] },
    nodeId: id, unitId: id, typeId: id, portId: id, edgeId: id, name: text, value: text,
    property: { type: "string", enum: ["name", "description"] },
    properties: object({ name: text, description: text }),
    edgeIds: { type: "array", maxItems: 128, items: id },
    from: endpoint, to: endpoint,
  }, ["kind"]),
};

const schema = new Ajv({ ownProperties: true });
const definitions = [
  {
    name: "inspect_blueprint",
    description: "Inspect the qbg project, trust status, nodes and edges. Follow page.nextOffset until null.",
    parameters: object({ path, offset }),
  },
  {
    name: "inspect_node",
    description: "Read one unique node's name, description and ports. Use read_source with its nodeId for code.",
    parameters: object({ path, nodeId: id }, ["nodeId"]),
  },
  {
    name: "list_node_types",
    description: "List static node types in the bundled qbg catalog for this project, or the default catalog if absent.",
    parameters: object({ path }),
  },
  {
    name: "inspect_connections",
    description: "Inspect edges, cross-unit channels and dependencies. Follow page.nextOffset until null.",
    parameters: object({ path, offset }),
  },
  {
    name: "validate_blueprint",
    description: "Check qbg schema, plugin locks and semantics. Follow page.nextOffset for further diagnostics.",
    parameters: object({ path, offset }),
  },
  {
    name: "propose_blueprint_edit",
    description: "Preview a qbg edit against the sha256 from inspection. Use node-property with nodeId, property and value for a description change. Requires separate approval to write.",
    parameters: object({
      path, expectedSha256: { type: "string", pattern: "^[a-f0-9]{64}$" }, ops: operations,
    }, ["expectedSha256", "ops"]),
  },
].map(spec => ({ ...spec, accepts: schema.compile(spec.parameters) }));

async function snapshot(workspace: Workspace, path: string | undefined, signal: AbortSignal) {
  if (path !== undefined) return workspace.read(path, signal);
  const optional = async (candidate: string) => {
    try {
      return await workspace.read(candidate, signal);
    } catch (error) {
      if (error instanceof AgentError && error.code === "FILE_NOT_FOUND") return undefined;
      throw error;
    }
  };
  const root = await optional("blueprint.json");
  const nested = await optional("blueprint/blueprint.json");
  if (root && nested) throw new AgentError("AMBIGUOUS_BLUEPRINT", "Choose blueprint.json or blueprint/blueprint.json explicitly.");
  return root ?? nested;
}

/** Each call uses a new, bounded workspace snapshot. Only the host can apply a proposal. */
export function blueprintTools(workspace: Workspace, proposals: ProposalStore): Tool[] {
  return definitions.map(({ accepts, ...spec }) => ({
    ...spec,
    access: spec.name === "propose_blueprint_edit" ? "propose" : "read",
    async execute(args, { signal }) {
      checkCancelled(signal);
      if (!accepts(args)) throw new AgentError("INVALID_ARGUMENTS", "Invalid blueprint tool parameters.");
      const file = await snapshot(workspace, args.path as string | undefined, signal);
      if (!file && spec.name !== "list_node_types")
        throw new AgentError("FILE_NOT_FOUND", "No blueprint found. Specify a workspace-relative blueprint.json.");
      if (spec.name === "propose_blueprint_edit" && file?.sha256 !== args.expectedSha256)
        throw new AgentError("STALE_FILE", "The blueprint changed. Inspect it again before proposing edits.");
      const { query } = await import("./qbg.ts");
      checkCancelled(signal);
      return query(spec.name, args, file, proposals, signal);
    },
  }));
}
