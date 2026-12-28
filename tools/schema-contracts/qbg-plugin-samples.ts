import { join } from "node:path";
import { compileNodePropertiesSchema, evaluateNodeProperties, type NodeDefinitionDescriptor } from "./plugin-descriptors.js";
import { checkedJson, QbgError } from "./qbg-core.js";
import type { CheckedPlugin } from "./qbg-plugin-validation.js";

const pointer = (key: string) => key.replaceAll("~", "~0").replaceAll("/", "~1");
const portFields = ["name", "direction", "kind", "typeId"] as const;
const limits = ["minConnections", "maxConnections"] as const;

/** Only JSON cases and declarations from this check's private Registry are used. */
export function checkSamples(plugin: CheckedPlugin, text: string): { passed: number; expectedFailures: number } {
  const file = join(plugin.directory, "tests.json");
  const { pluginId } = plugin.descriptor.manifest;
  function fail(exitCode: number, code: string, path: string, message: string, hint: string): never {
    const diagnostic = { severity: "error" as const, code, path, message, hint, file, pluginId };
    throw new QbgError(exitCode, code, message, [diagnostic], { file, pluginId });
  }
  function format(path: string, hint: string): never {
    fail(4, "SAMPLE_FORMAT", path, "Invalid plugin test case format.", hint);
  }
  function fields(value: unknown, path: string, allowed: readonly string[]): asserts value is Record<string, unknown> {
    if (!value || typeof value !== "object" || Array.isArray(value)) format(path, "Use a JSON object.");
    for (const key of Object.keys(value)) {
      if (!allowed.includes(key)) format(path + "/" + pointer(key), "Remove this unsupported field.");
    }
  }

  let suite: unknown;
  try { suite = checkedJson(text, 4); }
  catch (e) {
    if (!(e instanceof QbgError)) throw e;
    fail(4, e.code, "", e.message, "Supply a single UTF-8 tests.json object without duplicate keys.");
  }
  fields(suite, "", ["cases"]);
  if (!Array.isArray(suite.cases) || !suite.cases.length) format("/cases", "Supply a nonempty array of test cases.");

  const validators = new Map<NodeDefinitionDescriptor, ReturnType<typeof compileNodePropertiesSchema>>();
  let expectedFailures = 0;
  for (const [i, sample] of suite.cases.entries()) {
    const path = "/cases/" + i;
    fields(sample, path, ["typeId", "nodeDefinitionVersion", "ports", "properties", "expect"]);
    if (typeof sample.typeId !== "string" || !sample.typeId)
      format(path + "/typeId", "Specify a node type declared by this plugin.");
    if (typeof sample.nodeDefinitionVersion !== "string" || !sample.nodeDefinitionVersion)
      format(path + "/nodeDefinitionVersion", "Use the version of this node definition.");
    if (sample.expect !== "pass" && sample.expect !== "fail")
      format(path + "/expect", "Use 'pass' or 'fail' for property validation.");
    if (!Object.hasOwn(sample, "properties"))
      format(path + "/properties", "Include the JSON value to validate against propertiesSchema.");

    const entry = plugin.registry.getNode(sample.typeId, sample.nodeDefinitionVersion);
    if (!entry || entry.pluginId !== pluginId) {
      const local = plugin.descriptor.nodeDefinitions.some(n => n.typeId === sample.typeId);
      fail(5, "SAMPLE_NODE_UNKNOWN", path + (local ? "/nodeDefinitionVersion" : "/typeId"),
        "This node and version do not belong to the plugin.", "Copy typeId and nodeDefinitionVersion from plugin.json.");
    }
    const node = entry.declaration;
    // A negative case may omit ports. Incorrect ports or an unresolved node
    // never count as the expected property validation failure.
    if (sample.expect === "pass" || Object.hasOwn(sample, "ports")) {
      const at = path + "/ports";
      if (!Array.isArray(sample.ports)) format(at, "Include the complete array of static ports.");
      const remaining = new Map(node.ports.map(port => [port.id, port]));
      for (const [j, port] of sample.ports.entries()) {
        const location = at + "/" + j;
        fields(port, location, ["id", ...portFields, ...limits]);
        const declared = typeof port.id === "string" && remaining.get(port.id);
        if (!declared) fail(5, "SAMPLE_PORT_ID", location + "/id", "Unknown or repeated port ID.",
          "Use each declared port ID exactly once.");
        remaining.delete(declared.id);
        for (const key of [...portFields, ...limits]) {
          if ((key === "minConnections" || key === "maxConnections") && !Object.hasOwn(port, key)) continue;
          if (port[key] !== declared[key]) fail(5, "SAMPLE_PORT_MISMATCH", location + "/" + key,
            "The sample port differs from the declaration.", "Match this field to the same port ID in plugin.json.");
        }
      }
      if (remaining.size) fail(5, "SAMPLE_PORT_MISSING", at, "A declared port is missing.",
        "Provide one sample entry for each static port.");
    }

    let validate = validators.get(node);
    if (!validate) {
      validate = compileNodePropertiesSchema(node.propertiesSchema);
      validators.set(node, validate);
    }
    const result = evaluateNodeProperties(validate, sample.properties);
    if (result.status !== "evaluated") fail(5, "SAMPLE_PROPERTIES_EVALUATION", path + "/properties",
      "Could not evaluate the node properties.", "Check propertiesSchema and simplify the sample.");
    if (sample.expect === "fail") {
      if (result.valid) fail(5, "SAMPLE_UNEXPECTED_PASS", path + "/expect", "The properties unexpectedly passed.",
        "Provide an invalid property value or change the expectation to 'pass' and include ports.");
      expectedFailures++;
    } else if (!result.valid) {
      const error = result.errors[0];
      const key = error?.params.missingProperty ?? error?.params.additionalProperty;
      const field = typeof key === "string" ? "/" + pointer(key) : "";
      fail(5, "SAMPLE_PROPERTIES", path + "/properties" + (error?.instancePath ?? "") + field,
        "The sample properties violate the node schema.", "Check the " + (error?.keyword ?? "properties") + " constraint in plugin.json.");
    }
  }
  if (expectedFailures === suite.cases.length)
    format("/cases", "Include at least one passing case with its complete port list.");
  return { passed: suite.cases.length, expectedFailures };
}
