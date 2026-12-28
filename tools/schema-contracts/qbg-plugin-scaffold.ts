import type { PluginDescriptor } from "./plugin-descriptors.js";
import { QbgError } from "./qbg-core.js";

// A portable subset for new packages. Existing descriptors use the registry's
// own schema, which also permits other IDs and version formats.
const pluginId = /^[A-Za-z0-9][A-Za-z0-9_-]*(?:\.[A-Za-z0-9][A-Za-z0-9_-]*)*$/;
const semver = /^(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$/;

const fields = ["type", "id", "name", "version"] as const;
type ScaffoldField = typeof fields[number];
export type ScaffoldOptions = Record<ScaffoldField, string>;

export function validateScaffoldField(field: ScaffoldField, value: string): void {
  if (field === "type" && value !== "node")
    throw new QbgError(2, "PLUGIN_TYPE_UNSUPPORTED", "Use --type node to create a static node plugin.");
  if (field === "id" && !pluginId.test(value))
    throw new QbgError(2, "PLUGIN_ID_INVALID",
      "Use --id with one or more dot-separated segments such as org.example.demo. Start each with an ASCII letter or digit, then use letters, digits, _ or -.");
  if (field === "name" && (!value.trim() || /[\p{Cc}\p{Cs}\p{Zl}\p{Zp}]/u.test(value)))
    throw new QbgError(2, "PLUGIN_NAME_INVALID", "Use --name with a nonempty, single-line display name.");
  if (field === "version") {
    const match = semver.exec(value);
    if (!match || match[1]?.split(".").some(part => /^0\d+$/.test(part)))
      throw new QbgError(2, "PLUGIN_VERSION_INVALID", "Use --version with a semantic version such as 1.0.0 or 1.2.3-beta.1+build.4.");
  }
}

export function scaffold(options: ScaffoldOptions): Record<string, string> {
  for (const field of fields) validateScaffoldField(field, options[field]);
  const { id, name, version } = options;

  const node = { typeId: id + "/echo", nodeDefinitionVersion: version };
  const targetId = id + "/application";
  const typeId = id + "/text";
  const ports = [
    { id: "in", name: "Input", direction: "in", kind: "data", typeId },
    { id: "out", name: "Output", direction: "out", kind: "data", typeId },
  ];
  const properties = { label: "Hello" };
  const descriptor: PluginDescriptor = {
    descriptorVersion: "1.0-draft",
    manifest: {
      manifestVersion: "1.0-draft", pluginId: id, package: id, version,
      pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2],
      nodeTypes: [node.typeId], targets: [targetId],
      capabilities: ["nodes.define", "types.define", "target.lower"], dependencies: [],
    },
    nodeDefinitions: [{
      ...node, title: name, supportedTargets: [targetId],
      propertiesSchema: {
        type: "object", required: ["label"], additionalProperties: false,
        properties: { label: { type: "string", minLength: 1, default: properties.label } },
      },
      portMode: "static", ports,
    }],
    types: [{ typeId, compatibleTo: [] }],
    targets: [{ targetId, supportedNodeDefinitions: [node] }],
    bridges: [],
  };
  const tests = { cases: [
    { ...node, ports, properties, expect: "pass" },
    { ...node, properties: { label: 42 }, expect: "fail" },
  ] };

  return {
    "plugin.json": JSON.stringify(descriptor, null, 2) + "\n",
    "tests.json": JSON.stringify(tests, null, 2) + "\n",
    "README.md": `# ${id} ${version}

This Blueprint v2 plugin declares the static node \`${node.typeId}\` for the
\`${targetId}\` target. Its Input and Output ports both use \`${typeId}\`.
The declaration describes the interface. It includes no runtime implementation.

Edit \`plugin.json\` and keep the matching examples in \`tests.json\` up to date.
The node requires a nonempty string label. The first case checks both ports
and accepts "Hello". The second checks that the contract rejects a number.

Run these commands from the parent directory. Replace \`demo\` with the name
of this plugin folder. Keep the output in a separate directory.

\`\`\`sh
qbg plugins doctor ./demo --json
qbg plugins validate ./demo --json
qbg plugins test ./demo --json
qbg plugins pack ./demo --out ./dist --dry-run --json
\`\`\`

Review the file list before removing \`--dry-run\`. Packing grants no trust.
Verify the descriptor digest independently before adding it to a test catalog.
`,
  };
}
