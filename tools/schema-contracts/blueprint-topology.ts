// P2D topology editing helpers. Pure data/span utilities only: no file I/O,
// no Qt semantics and no second set of graph validation rules.
import { JSON_SPAN_LIMITS, type JsonValueSpan } from "./json-value-spans.js";

export type TopologyJson =
  | null
  | boolean
  | number
  | string
  | readonly TopologyJson[]
  | { readonly [key: string]: TopologyJson };

export class TopologyValueError extends Error {
  constructor(
    readonly code: "INVALID_EDIT" | "RESOURCE_LIMIT",
    message: string,
  ) {
    super(message);
  }
}

const isPlainObject = (value: unknown): value is Record<string, unknown> => {
  if (value === null || typeof value !== "object" || Array.isArray(value)) return false;
  const prototype = Object.getPrototypeOf(value);
  return prototype === Object.prototype || prototype === null;
};

const own = (value: unknown, key: string): unknown =>
  value !== null && typeof value === "object"
    ? Object.getOwnPropertyDescriptor(value, key)?.value
    : undefined;

/**
 * Copies a caller-supplied JSON value before any asynchronous boundary or
 * validation step. Cycles, accessors, non-finite numbers and non-JSON data
 * are rejected instead of being silently normalized.
 */
export function copyTopologyJson(input: unknown): unknown {
  type ValueFrame = {
    readonly type: "value";
    readonly value: unknown;
    readonly depth: number;
    readonly assign: (value: unknown) => void;
  };
  type ExitFrame = { readonly type: "exit"; readonly value: object };
  let root: unknown;
  const stack: (ValueFrame | ExitFrame)[] = [
    { type: "value", value: input, depth: 0, assign: value => { root = value; } },
  ];
  const active = new Set<object>();
  let count = 0;

  while (stack.length) {
    const frame = stack.pop()!;
    if (frame.type === "exit") {
      active.delete(frame.value);
      continue;
    }
    const { value, depth, assign } = frame;
    count++;
    if (count > JSON_SPAN_LIMITS.values) {
      throw new TopologyValueError("RESOURCE_LIMIT", "Edit data exceeds the indexed value limit");
    }
    if (value === null || typeof value === "string" || typeof value === "boolean") {
      assign(value);
      continue;
    }
    if (typeof value === "number") {
      if (!Number.isFinite(value)) throw new TopologyValueError("INVALID_EDIT", "Edit data requires finite JSON numbers");
      assign(value);
      continue;
    }
    if (typeof value !== "object") throw new TopologyValueError("INVALID_EDIT", "Edit data must be JSON");
    if (depth > JSON_SPAN_LIMITS.depth) {
      throw new TopologyValueError("RESOURCE_LIMIT", "Edit data exceeds the container depth limit");
    }
    if (active.has(value)) throw new TopologyValueError("INVALID_EDIT", "Edit data must be acyclic JSON");
    if (Array.isArray(value)) {
      if (value.length > JSON_SPAN_LIMITS.values) {
        throw new TopologyValueError("RESOURCE_LIMIT", "Edit data exceeds the indexed value limit");
      }
      const output: unknown[] = new Array(value.length);
      assign(output);
      active.add(value);
      stack.push({ type: "exit", value });
      for (let index = value.length - 1; index >= 0; index--) {
        const descriptor = Object.getOwnPropertyDescriptor(value, String(index));
        if (!descriptor || !("value" in descriptor) || !descriptor.enumerable) {
          throw new TopologyValueError("INVALID_EDIT", "Edit arrays must contain dense JSON data items");
        }
        const child = descriptor.value;
        stack.push({
          type: "value", value: child, depth: depth + 1,
          assign: result => { output[index] = result; },
        });
      }
      continue;
    }
    if (!isPlainObject(value)) throw new TopologyValueError("INVALID_EDIT", "Edit data must contain plain JSON objects");
    if (Object.getOwnPropertySymbols(value).length) {
      throw new TopologyValueError("INVALID_EDIT", "Edit data must contain string JSON object keys");
    }
    const output: Record<string, unknown> = {};
    assign(output);
    active.add(value);
    stack.push({ type: "exit", value });
    const keys = Object.keys(value);
    for (const key of keys) {
      const descriptor = Object.getOwnPropertyDescriptor(value, key);
      if (!descriptor || !("value" in descriptor)) {
        throw new TopologyValueError("INVALID_EDIT", "Edit data must contain plain JSON properties");
      }
      Object.defineProperty(output, key, {
        value: undefined, enumerable: true, writable: true, configurable: true,
      });
    }
    for (let index = keys.length - 1; index >= 0; index--) {
      const key = keys[index];
      const descriptor = Object.getOwnPropertyDescriptor(value, key)!;
      const child = descriptor.value;
      stack.push({
        type: "value", value: child, depth: depth + 1,
        assign: result => {
          Object.defineProperty(output, key, {
            value: result, enumerable: true, writable: true, configurable: true,
          });
        },
      });
    }
  }
  return root;
}

/** Serializes already-copied JSON data without losing explicit negative zero. */
export function serializeTopologyJson(value: unknown): string {
  type ValueTask = { readonly type: "value"; readonly value: unknown };
  type TextTask = { readonly type: "text"; readonly text: string };
  const output: string[] = [];
  const stack: (ValueTask | TextTask)[] = [{ type: "value", value }];
  while (stack.length) {
    const task = stack.pop()!;
    if (task.type === "text") {
      output.push(task.text);
      continue;
    }
    const current = task.value;
    if (current === null) output.push("null");
    else if (typeof current === "string") output.push(JSON.stringify(current));
    else if (typeof current === "boolean") output.push(current ? "true" : "false");
    else if (typeof current === "number") {
      if (!Number.isFinite(current)) throw new TopologyValueError("INVALID_EDIT", "Edit data requires finite JSON numbers");
      output.push(Object.is(current, -0) ? "-0" : JSON.stringify(current));
    } else if (Array.isArray(current)) {
      output.push("[");
      stack.push({ type: "text", text: "]" });
      for (let index = current.length - 1; index >= 0; index--) {
        if (index < current.length - 1) stack.push({ type: "text", text: "," });
        stack.push({ type: "value", value: current[index] });
      }
    } else if (current !== null && typeof current === "object") {
      const keys = Object.keys(current);
      output.push("{");
      stack.push({ type: "text", text: "}" });
      for (let index = keys.length - 1; index >= 0; index--) {
        const key = keys[index];
        const child = Object.getOwnPropertyDescriptor(current, key)?.value;
        if (index < keys.length - 1) stack.push({ type: "text", text: "," });
        stack.push({ type: "value", value: child });
        stack.push({ type: "text", text: JSON.stringify(key) + ":" });
      }
    } else {
      throw new TopologyValueError("INVALID_EDIT", "Edit data must be JSON");
    }
  }
  return output.join("");
}

export interface StaticPortDeclaration {
  readonly id: string;
  readonly name: string;
  readonly direction: string;
  readonly kind: string;
  readonly typeId: string;
}

/**
 * Explicit root `properties.*.default` values from a validated properties
 * schema. Boolean schemas and undeclared/pattern-only properties never get
 * synthesized values.
 */
export function declaredPropertyDefaults(schema: unknown): Record<string, unknown> {
  const result: Record<string, unknown> = {};
  if (!isPlainObject(schema)) return result;
  const properties = own(schema, "properties");
  if (!isPlainObject(properties)) return result;
  for (const property of Object.keys(properties)) {
    const propertySchema = own(properties, property);
    if (!isPlainObject(propertySchema)) continue;
    if (!Object.getOwnPropertyDescriptor(propertySchema, "default")) continue;
    const defaultValue = Object.getOwnPropertyDescriptor(propertySchema, "default")!.value;
    const cloned = copyTopologyJson(defaultValue);
    Object.defineProperty(result, property, {
      value: cloned, enumerable: true, writable: true, configurable: true,
    });
  }
  return result;
}

export function declaredStaticPorts(definition: Readonly<{ ports: readonly unknown[] }>): StaticPortDeclaration[] {
  return definition.ports.map(port => {
    const record = port as Record<string, unknown>;
    return {
      id: String(record.id),
      name: String(record.name),
      direction: String(record.direction),
      kind: String(record.kind),
      typeId: String(record.typeId),
    };
  });
}

export function mergeNodeProperties(
  defaults: Readonly<Record<string, unknown>>,
  provided: Readonly<Record<string, unknown>>,
): Record<string, unknown> {
  const result: Record<string, unknown> = {};
  for (const key of Object.keys(defaults)) {
    Object.defineProperty(result, key, {
      value: defaults[key], enumerable: true, writable: true, configurable: true,
    });
  }
  for (const key of Object.keys(provided)) {
    Object.defineProperty(result, key, {
      value: provided[key], enumerable: true, writable: true, configurable: true,
    });
  }
  return result;
}

export interface TextRange {
  readonly start: number;
  readonly end: number;
  readonly text?: string;
}

export function applyTextRanges(text: string, ranges: readonly TextRange[]): string {
  const ordered = [...ranges].sort((left, right) => right.start - left.start);
  let boundary = text.length;
  let result = text;
  for (const range of ordered) {
    if (!Number.isSafeInteger(range.start) || !Number.isSafeInteger(range.end) ||
      range.start < 0 || range.end < range.start || range.end > boundary) {
      throw new TopologyValueError("INVALID_EDIT", "Overlapping or invalid text spans");
    }
    result = result.slice(0, range.start) + (range.text ?? "") + result.slice(range.end);
    boundary = range.start;
  }
  return result;
}

const jsonWhitespace = (character: string): boolean =>
  character === " " || character === "\t" || character === "\r" || character === "\n";

/** Appends one element after the current last item while retaining existing separators. */
export function appendArrayItemRange(
  sourceText: string,
  arraySpan: JsonValueSpan,
  itemText: string,
): TextRange {
  if (arraySpan.kind !== "array" || !arraySpan.items) {
    throw new TopologyValueError("INVALID_EDIT", "Target collection is not an indexed JSON array");
  }
  const items = arraySpan.items;
  if (items.length === 0) {
    const position = arraySpan.end - 1;
    return { start: position, end: position, text: itemText };
  }
  const last = items[items.length - 1];
  let whitespaceStart = last.start;
  while (whitespaceStart > arraySpan.start + 1 && jsonWhitespace(sourceText[whitespaceStart - 1])) {
    whitespaceStart--;
  }
  const leadingWhitespace = sourceText.slice(whitespaceStart, last.start);
  return { start: last.end, end: last.end, text: "," + leadingWhitespace + itemText };
}

/**
 * Deletes array items by source position. Remaining item tokens and all text
 * outside the array retain their original spelling; separators adjacent to a
 * removed run are removed as a unit.
 */
export function arrayRemovalRanges(
  arraySpan: JsonValueSpan,
  indices: readonly number[],
): TextRange[] {
  if (arraySpan.kind !== "array" || !arraySpan.items) {
    throw new TopologyValueError("INVALID_EDIT", "Target collection is not an indexed JSON array");
  }
  const items = arraySpan.items;
  const removed = [...new Set(indices)].sort((left, right) => left - right);
  if (removed.length === 0) return [];
  if (removed.some(index => !Number.isSafeInteger(index) || index < 0 || index >= items.length)) {
    throw new TopologyValueError("INVALID_EDIT", "Array removal index is out of range");
  }
  if (removed.length === items.length) {
    return [{ start: arraySpan.start + 1, end: arraySpan.end - 1, text: "" }];
  }
  const removedSet = new Set(removed);
  const ranges: TextRange[] = [];
  let index = 0;
  while (index < items.length) {
    if (!removedSet.has(index)) {
      index++;
      continue;
    }
    const start = index;
    while (index + 1 < items.length && removedSet.has(index + 1)) index++;
    const end = index;
    if (start === 0) {
      ranges.push({ start: items[start].start, end: items[end + 1].start, text: "" });
    } else {
      ranges.push({ start: items[start - 1].end, end: items[end].end, text: "" });
    }
    index++;
  }
  return ranges;
}
