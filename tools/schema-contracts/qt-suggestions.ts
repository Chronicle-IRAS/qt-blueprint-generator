// Local, deterministic plans for the Qt editor's trusted static definitions.
// These are candidate edits only. The document editor reauthorizes every target.
import type { BlueprintWireEdit } from "./blueprint-document-protocol.js";
import type { BlueprintNodeData } from "./blueprint-document-reader.js";
import { QT_NODE_TYPE_IDS as Qt, resolveQtNodeKind } from "./qt-target-contract.js";
import { deferredInteraction, workflowDraft, workflowChange, workflowLimit } from "./qt-workflow.js";

export type PlanMode = "draft" | "connect" | "modify";
type Endpoint = { nodeId: string; portId: string };
export type Chart = {
  units: readonly { id: string; targetId: string }[];
  nodes: readonly BlueprintNodeData[];
  edges: readonly { id: string; kind: "control" | "data" | "event"; source: Endpoint; target: Endpoint }[];
};
export type PlanFailure = { code: string; message: string };
type Plan = BlueprintWireEdit[] | PlanFailure;
type Edge = Extract<BlueprintWireEdit, { kind: "add-edge" }>;
type Node = Extract<BlueprintWireEdit, { kind: "add-node" }>;

function link(edgeId: string, from: string, to: string, port: string): Edge {
  return {
    kind: "add-edge", edgeId,
    from: { nodeId: from, portId: port + "-out" },
    to: { nodeId: to, portId: port + "-in" },
  };
}

// A step is the only numeric part of a counter we edit. Keep the full token
// for edits, including a compound number such as "twenty-one" or "二十一".
const small = "zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen".split(" ");
const tens = "twenty thirty forty fifty sixty seventy eighty ninety".split(" ");
const chineseNumerals = "零〇一二三四五六七八九十百千万亿两兩萬億";
const numeral = "(?:[+-]?\\d+|[" + chineseNumerals + "]+|(?:" + tens.join("|") +
  ")(?:[ -](?:" + small.slice(1, 10).join("|") + "))?|" + small.join("|") + ")";
const stepPrefix = /(?:步[长長]|(?<!添)加|增量|\b(?:step(?: size)?|increments?|increases?|adds?)\b)\s*(?:(?:[改换变调](?:成|为|到)|设置?为|是|为|到|to|by|of|is|=|[:：])\s*)?/;
const amount = "(" + numeral + ")(?![a-z\\d" + chineseNumerals + "])";
const stepPattern = new RegExp(stepPrefix.source + amount, "gi");
const plusStep = new RegExp("\\+" + amount, "gi");
const stepRange = new RegExp("^(?:步[长長]|step(?: size)?)\\s*(?:从|from\\s+)?(" + numeral +
  ")\\s*(?:改成|改为|变成|换成|到|to|with)\\s*(" + numeral + ")$", "i");

// These are explicit requests even when the amount is missing or unsupported.
// "Increment a counter" or "添加一个按钮" on its own supplies no step.
const explicitStep = /步[长長]|增量|(?:每次|一次|计数|計數)(?:点击|点|按下)?(?:按钮)?\s*增?加(?!载)|加\s*[负負半点若+-]|\bstep\b|\bcounter\s+by\b|\b(?:increments?|increases?|adds?)\s+(?:by|of|to|is|half|negative)\b/i;
const numberContinuation = new RegExp("^(?:[.点點和或到至]\\s*[\\d" + chineseNumerals + "]|[%％半/⁄∕~～–—\\p{No}-]|分之|" +
  "(?:(?:and|to)\\s+)?(?:" + numeral + "(?![a-z])|(?:a\\s+)?(?:half|quarters?|thirds?|(?:four|fif|six|seven|eigh|nin|ten)ths?|" +
  "point|hundred|thousand|million|billion|trillion|percent)\\b))", "iu");
// Bare addition can describe a quantity of objects. Only accept an amount
// that ends the clause or is followed by a counter instruction.
const stepEnd = /^(?:[个個]?(?:$|[，。,.!！?？;；])|并|再|后|(?:and|then)\b|(?:(?:on|per|each|every)\s+)+(?:button\s+)?click\b|to\s+(?:the\s+)?count(?:er)?\b)/i;

function stepValue(raw: string): number {
  if (/^[+-]?\d+$/.test(raw)) return Number(raw);
  if (raw === "两" || raw === "兩") return 2;
  const digits = "零一二三四五六七八九";
  if (raw.length === 1 && digits.includes(raw)) return digits.indexOf(raw);
  const chinese = /^([一二三四五六七八九]?)十([一二三四五六七八九]?)$/.exec(raw);
  if (chinese) return 10 * digits.indexOf(chinese[1] || "一") + digits.indexOf(chinese[2] || "零");
  const [first, last] = raw.toLowerCase().split(/[ -]/);
  const ten = tens.indexOf(first);
  return ten < 0 ? small.indexOf(first) : 10 * (ten + 2) + (last ? small.indexOf(last) : 0);
}

function stepMatches(text: string) {
  const parts = Array.from(text.matchAll(stepPattern));
  // An explicit "+2" also works with "counter +2" and "步长改成 +2".
  const matches = parts.length ? parts : Array.from(text.matchAll(plusStep));
  return matches.flatMap(match => {
    const end = match.index + match[0].length;
    const tail = text.slice(end).trimStart();
    // "Step 2: validate the input" is a numbered instruction.
    if (/^step\s/i.test(match[0]) && /^[:：]/.test(tail)) return [];
    const incomplete = numberContinuation.test(tail);
    if (!incomplete && /^(?:加|adds?\b|increases?\b|\+)/i.test(match[0]) && !stepEnd.test(tail)) return [];
    const value = incomplete ? NaN : stepValue(match[1]);
    return { text: match[0], start: end - match[1].length, end, value };
  });
}
const validStep = (value: number) => Number.isSafeInteger(value) && value > 0;
const invalidStep = (zh: boolean) => ({
  code: "STEP_INVALID",
  message: zh ? "请指定一个正整数步长，例如「把步长改为 2」。" : "Specify one positive whole step, for example “Change the step to 2”.",
});

const negative = /不要|不应|别改|禁止|不连|不可|无需|不需|不变|跳过|不改|忽略|\b(?:no|never|not|avoid|skip|except|without|don['’]t|unchanged)\b/i;
const decrement = /倒计|倒計|递减|減少|减少|减去|步长为负|每次.*(?:减|減)|\b(?:count[\s-]?down|decrement\w*|decreas\w*|subtract\w*|minus|backwards)\b/i;
const positiveCounterOnly = (zh: boolean): PlanFailure => ({
  code: "COUNTER_UNSUPPORTED",
  message: zh ? "本地计数器仅支持正整数递增。倒计时或递减请改用手动编辑。" :
    "The local counter supports positive increments only. Specify countdowns and decrements manually.",
});

const initialPattern = /(?:(?:初始值?|起始值?|初值|\binitial(?: value| count)?\b)\s*(?:[为是:=：]|is|of)?\s*|\bstart(?:s|ing)?(?: the counter)?\s+(?:at|from|with)\s*|从\s*(?=[+-]?\d+\s*开始))([+-]?\d+)(?![\da-z]|\.\d)/gi;
const invalidInitial = (zh: boolean): PlanFailure => ({
  code: "INITIAL_INVALID",
  message: zh ? "请明确指定一个整数初始值，例如「初始值 8」。" : "Specify one whole initial value, for example “Start at 8”.",
});

function draft(unitId: string, prompt: string, zh: boolean, types: ReadonlySet<string>): Plan {
  const node = (nodeId: string, typeId: string, name: string, description?: string): Node => ({
    kind: "add-node", nodeId, typeId, unitId, properties: description ? { name, description } : { name },
  });
  const counter = /计数器|計數器|步[长長]|\bcounter\b|\bincrements?\b|(?:点击|每次|按下|按钮).*(?:计数|計數|加\s*[负負半]|\+)/i.test(prompt)
    || (/(?:点击|每次|按下|按钮|\b(?:click|button)\b)/i.test(prompt) &&
      stepMatches(prompt).length > 0);
  if (decrement.test(prompt) && (counter || /倒计|倒計|递减|\b(?:count[ -]?down|decrement)\b/i.test(prompt)))
    return positiveCounterOnly(zh);
  if (!counter) return workflowDraft(unitId, prompt, zh, types);
  const starts = Array.from(prompt.matchAll(initialPattern));
  const initial = starts.length ? Number(starts[0][1]) : 0;
  if (starts.length > 1 || !Number.isSafeInteger(initial) ||
      (!starts.length && /初始|起始|初值|从.*开始|\binitial\b|\bstart(?:s|ing)?\s+(?:at|from|with)\b/i.test(prompt))) {
    return invalidInitial(zh);
  }
  const action = prompt.replace(initialPattern, "");
  const matches = stepMatches(action);
  const step = matches[0]?.value ?? 1;
  const remainder = matches.length ? action.replace(matches[0].text, "") : action;
  if (!validStep(step) || matches.length > 1 || explicitStep.test(remainder)) return invalidStep(zh);
  const otherNumbers = remainder.replace(/1\s*次|\b1\s*click\b/gi, "");
  if (/\d/.test(otherNumbers)) return invalidStep(zh);
  const logic = zh
    ? "计数从 " + initial + " 开始。每次点击按钮，计数加 " + step + "，输出消息和当前计数。"
    : "Start the counter at " + initial + ". On each button click, increment by " + step + " and output the message and count.";
  const page = zh ? "显示计数按钮和当前计数，点击时使用逻辑模块指定的步长。" :
    "Show a button and the current count. Use the step specified by the logic module.";
  return [
    node("start", Qt.Start, zh ? "开始" : "Start"),
    node("logic", Qt.LogicModule, zh ? "计数器" : "Counter", logic),
    node("page", Qt.UiPage, zh ? "计数页面" : "Counter view", page + deferredInteraction(prompt, zh)),
    node("end", Qt.End, zh ? "结束" : "End"),
    link("start-logic", "start", "logic", "flow"),
    link("logic-page", "logic", "page", "flow"),
    link("page-end", "page", "end", "flow"),
    link("message", "logic", "page", "message"),
    link("count", "logic", "page", "count"),
  ];
}

function connect(chart: Chart, prompt: string, zh: boolean): Plan {
  const badQuery = (): PlanFailure => ({ code: "CONNECTION_UNCLEAR", message: zh
    ? "请指定要连接的端口，例如「补齐计数连线」。" : "Specify ports to connect, for example “Connect the count”." });
  if (negative.test(prompt) || /断开|拆除|移除|删除|\b(?:disconnect|remove|delete)\b/i.test(prompt)) return badQuery();
  const query = prompt.replace(/^(?:please\s+|请)/i, "").replace(/^(?:connect\b|link\b|连接|连线)\s*/i, "")
    .replace(/[。.!！]$/, "").trim();
  const pair = /^([\w-]+)(?:\.([\w-]+))?\s*(?:→|->|到|与|和|\b(?:to|and)\b)\s*([\w-]+)(?:\.([\w-]+))?$/i.exec(query);
  if (pair && (!!pair[2] !== !!pair[4])) return badQuery();
  const flow = /流程|顺序|控制|\bflow\b|\bcontrol\b/i.test(query);
  const count = /计数|数字|整数|数值|浮点|\b(?:count|number|int|integer|value|double)\b/i.test(query);
  const text = /消息|文字|文本|字符串|\b(?:text|message|q?string)\b/i.test(query);
  const data = /数据|\bdata\b/i.test(query);
  const items = /列表|目录|\b(?:list|items|QStringList)\b/i.test(query);
  const bytes = /字节|二进制|\b(?:byte|bytes|binary|QByteArray)\b/i.test(query);
  const record = /记录|字段|键值|\b(?:record|map|QVariantMap)\b/i.test(query);
  const allData = data && !(count || text || items || bytes || record);
  const all = !(flow || count || text || data || items || bytes || record);
  // A partial or unrecognized endpoint must never expand into "connect all".
  if (!pair && (/(?:→|->|到|与|和|节点|\b(?:to|and|nodes?)\b)/i.test(query) ||
      (all && !/^(?:(?:补齐|补全|补上|自动)?(?:所有|全部|剩余|缺失|可用|可兼容|兼容的?)*(?:端口|连线|连接)|(?:all |missing |remaining )?(?:compatible )?(?:links|connections|ports)|all)$/i.test(query)))) {
    return badQuery();
  }
  const ids = new Set(chart.edges.map(edge => edge.id));
  const result: Edge[] = [];
  const add = (source: BlueprintNodeData | undefined, target: BlueprintNodeData | undefined, port: string) => {
    if (!source || !target) return;
    if (pair?.[2] && (pair[2] !== port + "-out" || pair[4] !== port + "-in")) return;
    const from = source.ports.find(p => p.id === port + "-out" && p.direction === "out");
    const to = target.ports.find(p => p.id === port + "-in" && p.direction === "in");
    if (!from || !to || from.typeId !== to.typeId || from.kind !== to.kind ||
        (from.kind === "data" && from.name !== to.name)) return;
    if (chart.edges.some(edge => (edge.target.nodeId === target.id && edge.target.portId === to.id) ||
        (from.kind === "control" && edge.source.nodeId === source.id && edge.source.portId === from.id))) return;
    let id = port;
    for (let i = 2; ids.has(id); ++i) id = port + "-" + i;
    ids.add(id);
    result.push(link(id, source.id, target.id, port));
  };
  const addPorts = (from: BlueprintNodeData, to: BlueprintNodeData) => {
    for (const output of from.ports) {
      if (output.direction !== "out" || typeof output.id !== "string" || !output.id.endsWith("-out")) continue;
      const stem = output.id.slice(0, -4);
      if (pair || all || (output.kind === "control" ? flow :
          allData || (text && stem === "message") || (count && (stem === "count" || stem === "value")) ||
          (items && stem === "items") || (bytes && stem === "bytes") || (record && stem === "record")))
        add(from, to, stem);
    }
  };
  if (pair) {
    const from = chart.nodes.find(n => n.id === pair[1]), to = chart.nodes.find(n => n.id === pair[3]);
    if (!from || !to || from === to) return badQuery();
    addPorts(from, to);
  } else {
    const role = (kind: string) => chart.nodes.filter(node => resolveQtNodeKind(node.typeId) === kind);
    const start = role("Start"), logic = role("LogicModule"), page = role("UiPage"), end = role("End");
    if ([start, logic, page, end].some(nodes => nodes.length > 1)) {
      // Control and data must share the same immediate predecessor. Either
      // can establish adjacency; a reordered node array never does.
      const links = chart.edges.filter(edge => edge.kind === "control" || edge.kind === "data");
      const incoming = new Set(links.map(edge => edge.target.nodeId));
      const outgoing = new Map(links.map(edge => [edge.source.nodeId, edge.target.nodeId]));
      const conflict = links.some(edge => outgoing.get(edge.source.nodeId) !== edge.target.nodeId);
      const byId = new Map(chart.nodes.map(node => [node.id, node]));
      const first = chart.nodes.filter(n => !incoming.has(n.id));
      const visited = new Set<string>();
      let current: BlueprintNodeData | undefined = first[0];
      while (current && !visited.has(current.id)) {
        visited.add(current.id);
        const next = byId.get(outgoing.get(current.id) ?? "");
        if (next) addPorts(current, next);
        current = next;
      }
      if (conflict || first.length !== 1 || outgoing.size !== chart.nodes.length - 1 || visited.size !== chart.nodes.length || current)
        return { code: "AMBIGUOUS_PORTS", message: zh
          ? "有多个同类节点，请指定端口，如 logic.count-out → page.count-in。" :
            "Several nodes have the same role. Specify ports, e.g. logic.count-out → page.count-in." };
    } else {
      const chain = [...start, ...logic, ...page, ...end];
      for (let i = 1; i < chain.length; ++i) addPorts(chain[i - 1], chain[i]);
    }
  }
  if (result.length) return result;
  return { code: "NO_COMPATIBLE_PORTS", message: zh
    ? "没有可补齐的连线。请检查节点、已连接的端口、名称和类型。" : "No missing link matches. Check the nodes, existing links, port names and types." };
}

function modify(chart: Chart, prompt: string, zh: boolean, types: ReadonlySet<string>): Plan {
  if (negative.test(prompt)) return {
    code: "CHANGE_UNCLEAR", message: zh ? "请直接指定一项要应用的修改，例如「把步长改为 2」。" :
      "Describe a single positive instruction, such as “Change the step to 2”.",
  };
  // Structural commands require an exact ID. Never delete a fuzzy match.
  const remove = /^(?:(?:remove|delete)\s+node\s+|删除节点\s*)([\w-]+)$/i.exec(prompt);
  if (remove) {
    const nodeId = remove[1];
    const edgeIds = chart.edges.filter(e => e.source.nodeId === nodeId || e.target.nodeId === nodeId).map(e => e.id);
    return [{ kind: "remove-node", nodeId, edgeIds }];
  }
  const add = /^(?:add\s+|添加)(logic(?:\s+module)?|逻辑节点|ui(?:\s+page)?|页面节点)\s+([\w-]+)$/i.exec(prompt);
  if (add) {
    const typeId = /^(?:logic|逻辑)/i.test(add[1]) ? Qt.LogicModule : Qt.UiPage;
    return [{ kind: "add-node", nodeId: add[2], typeId, unitId: chart.units[0].id }];
  }
  const rename = /^(?:rename\s+node\s+|(?:把)?节点\s*)([\w-]+)(?:\s+to\s+|\s*改名为\s*)(.+)$/i.exec(prompt);
  if (rename) {
    const sourceIndex = chart.nodes.findIndex(node => node.id === rename[1]);
    return [{ kind: "node-property", sourceIndex, property: "name", valueLiteral: JSON.stringify(rename[2]) }];
  }
  if (decrement.test(prompt)) return positiveCounterOnly(zh);
  const command = prompt.replace(/^(?:请|please\s+)?(?:把|将|(?:set|change|replace|update)\s+)?(?:the\s+)?(?:计数器的?|counter\s+)?(?:每次)?\s*/i, "")
    .replace(/[。.!！]$/, "").trim();
  const range = stepRange.exec(command);
  const simple = stepMatches(command);
  // Only a complete command such as "add four" takes priority over requests
  // to insert a workflow stage or change a page.
  if (!range && (simple.length !== 1 || simple[0].text !== command)) {
    if (simple.some(match => command.startsWith(match.text) && Number.isNaN(match.value))) return invalidStep(zh);
    const workflow = workflowChange(chart, prompt, zh, types);
    if (workflow) return workflow;
    if (simple.length || explicitStep.test(command)) return invalidStep(zh);
    return {
      code: "CHANGE_UNCLEAR",
      message: zh ? "请描述步长变化，或在编辑区指定要增删改的节点和连线。" :
        "Describe a step change or specify the node and edge edits manually.",
    };
  }
  const step = range ? stepValue(range[2]) : simple[0].value;
  if (!validStep(step) || (range && !validStep(stepValue(range[1])))) return invalidStep(zh);
  const edits: BlueprintWireEdit[] = [];
  for (const [sourceIndex, node] of chart.nodes.entries()) {
    if (node.typeId !== Qt.LogicModule) continue;
    const p = node.properties;
    const description = p && typeof p === "object" && "description" in p ? p.description : undefined;
    if (typeof description !== "string") continue;
    const old = stepMatches(description);
    if (!old.length) continue;
    if (old.length !== 1 || edits.length) return {
      code: "AMBIGUOUS_STEP",
      message: zh ? "找到多个步长，请在编辑区指定要修改的节点和属性。" : "Several steps match. Specify the node and property in the edits.",
    };
    if (!validStep(old[0].value)) return invalidStep(zh);
    if (range && old[0].value !== stepValue(range[1])) return {
      code: "STEP_MISMATCH", message: zh ? "原步长与描述不符，请核对后重试。" :
        "The original step does not match the description. Check the current step and retry.",
    };
    const { start, end, value } = old[0];
    const revised = step === value ? description : description.slice(0, start) + step + description.slice(end);
    edits.push({ kind: "node-property", sourceIndex, property: "description", valueLiteral: JSON.stringify(revised) });
  }
  if (edits.length) return edits;
  return { code: "STEP_NOT_FOUND", message: zh
    ? "未找到明确的计数步长，请先在逻辑节点的描述中写明步长。" : "No step was found. Specify a step in the logic node description first." };
}

export function localPlan(chart: Chart, mode: PlanMode, prompt: string, zh: boolean, types: ReadonlySet<string>): Plan {
  // The original graph fixes the role of a page. A page-only description
  // change can safely add an interaction without creating a startup task.
  const limit = workflowLimit(prompt, zh, true);
  if (limit) return limit;
  switch (mode) {
    case "draft":
      if (negative.test(prompt)) return {
        code: "DRAFT_UNCLEAR", message: zh ? "请直接说明需要的蓝图，例如「按钮计数器，每次加 1」。" :
          "State the chart you want, for example “Button counter, increment by 1”.",
      };
      return draft(chart.units[0].id, prompt, zh, types);
    case "connect": return connect(chart, prompt, zh);
    case "modify": {
      const change = modify(chart, prompt, zh, types);
      const gate = workflowLimit(prompt, zh);
      if (!gate) return change;
      if (Array.isArray(change) && change.length === 1) {
        const edit = change[0];
        if (edit.kind === "node-property" && edit.property === "description"
            && resolveQtNodeKind(chart.nodes[edit.sourceIndex]?.typeId ?? "") === "UiPage") return change;
      }
      return gate;
    }
  }
}
