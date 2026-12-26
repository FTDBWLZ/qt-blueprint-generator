import { readFileSync } from "node:fs";
import { createHash } from "node:crypto";
import { beforeAll, expect, it } from "vitest";
import { handleBlueprintDocumentRequest, type BlueprintWireEdit } from "./blueprint-document-protocol.js";
import { handleCompileRequest } from "./blueprint-compile.js";
import { handleSuggestionRequest } from "./blueprint-suggestions.js";

const registry = JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/trust.json", import.meta.url), "utf8"));
const base = { protocolVersion: 2, requestId: "suggest-1", registry };
const empty = JSON.stringify({
  schemaVersion: 2, projectId: "sample", projectName: "Sample", pluginLocks: registry.trustedLocks,
  units: [{ id: "desktop", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
  nodes: [], edges: [], channels: [], driverBindings: [], extensions: { "org.example": { custom: "🔒" } },
}, null, 2);
const request = {
  ...base, operation: "suggest", sourceText: empty, mode: "draft", language: "zh_CN",
  prompt: "做一个按钮计数器，每点击一次加一，运行并导出",
};
const suggest = async (options: Record<string, unknown> = {}) => {
  const reply = await handleSuggestionRequest({ ...request, ...options });
  expect(reply).toMatchObject({ protocolVersion: 2, operation: "suggest", requestId: base.requestId, canGenerate: false });
  expect(reply.result.canGenerate).toBe(false);
  expect(reply.result).not.toHaveProperty("sourceText");
  if (reply.result.status !== "suggested") throw new Error(JSON.stringify(reply.result));
  return reply.result;
};
const reject = async (options: Record<string, unknown>, code?: string) => {
  const reply = await handleSuggestionRequest({ ...request, ...options });
  expect(reply).toMatchObject({
    canGenerate: false, result: { status: "failed", canGenerate: false, writeState: "not-written", ...(code ? { code } : {}) },
  });
  expect(reply.result).not.toHaveProperty("edits");
  expect(reply.result).not.toHaveProperty("sourceText");
};
const preview = async (sourceText: string, edits: readonly BlueprintWireEdit[]) => {
  const { result } = await handleBlueprintDocumentRequest({ ...base, operation: "preview", sourceText, edits });
  if (result.status !== "prepared") throw new Error(JSON.stringify(result));
  return result.sourceText;
};
const compile = (sourceText: string) => handleCompileRequest({
  ...base, operation: "compile", sourceText,
  expectedSha256: createHash("sha256").update(sourceText).digest("hex"),
});

let draft: Awaited<ReturnType<typeof suggest>>;
let chartText: string;
beforeAll(async () => {
  draft = await suggest();
  chartText = await preview(empty, draft.edits);
});

it("only suggests a draft and produces a compilable Qt chart after a separate preview", async () => {
  const plan = draft;
  expect(plan.edits).toHaveLength(9);
  expect(plan.changes).toHaveLength(9);
  expect(plan.changes[1].summary).toContain("计数加 1");
  expect(plan.affectedNodeIds).toEqual(["start", "logic", "page", "end"]);
  expect(plan.affectedEdgeIds).toHaveLength(5);
  expect(plan.changes.every(change => change.reason && change.summary)).toBe(true);
  const sourceText = chartText;
  expect(compile(sourceText).canGenerate).toBe(true);
  const chart = JSON.parse(sourceText);
  expect(chart.nodes[1].properties.description).toContain("1");
  expect(chart.nodes.every((node: { unitId: string }) => node.unitId === "desktop")).toBe(true);
  await reject({ sourceText }, "DRAFT_NOT_EMPTY");
});

it("changes only the requested step and preserves unrelated work including leading whitespace and opaque JSON", async () => {
  const first = chartText;
  const edited = await preview(first, [
    { kind: "node-property", sourceIndex: 2, property: "name", valueLiteral: '"My custom UI"' },
    { kind: "port-name", sourceIndex: 1, portIndex: 2, portId: "message-out", value: "标题" },
    { kind: "port-name", sourceIndex: 2, portIndex: 2, portId: "message-in", value: "标题" },
  ]);
  const sourceText = "\r\n" + edited.replace("🔒", "🔒-kept");
  const previous = JSON.parse(sourceText).nodes[1].properties.description;
  const plan = await suggest({ sourceText, mode: "modify", prompt: "把步长改为 2" });
  expect(plan.edits).toEqual([{
    kind: "node-property", sourceIndex: 1, property: "description", valueLiteral: JSON.stringify(previous.replace("1", "2")),
  }]);
  expect(plan.changes[0].nodeIds).toContain("logic");
  const revised = await preview(sourceText, plan.edits);
  expect(revised).toBe(sourceText.replace(JSON.stringify(previous), JSON.stringify(previous.replace("1", "2"))));
  expect(compile(revised).canGenerate).toBe(true);
});

it("can change an English counter from another language without replacing surrounding instructions", async () => {
  const plan = await suggest({ prompt: "Build a button counter, increment by three", language: "en" });
  const english = await preview(empty, plan.edits);
  const chart = JSON.parse(english);
  const old = chart.nodes[1].properties.description;
  expect(old).toContain("increment by 3");
  const sourceText = english.replace(old, "Keep 15 items. " + old + " Keep 4 labels.");
  const update = await suggest({ sourceText, mode: "modify", prompt: "步长设为 12" });
  expect(await preview(sourceText, update.edits)).toBe(sourceText.replace("increment by 3", "increment by 12"));
  await reject({ sourceText, mode: "modify", prompt: "Change the step to 3" }, "NO_CHANGE");
  await reject({ sourceText, mode: "modify", prompt: "Change step to 0" }, "STEP_INVALID");
  await reject({ sourceText, mode: "modify", prompt: "步长设为 2.5" });
  await reject({ sourceText, mode: "modify", prompt: "Use step 3, then step 4" }, "STEP_INVALID");
  await reject({ sourceText: sourceText.replace(old, old + " Increase by 7."), mode: "modify", prompt: "步长改成 2" }, "AMBIGUOUS_STEP");
});

it("uses the project's actual IDs, occupied inputs and requested types to suggest missing connections", async () => {
  const chart = JSON.parse(chartText);
  chart.nodes[1].id = "sensor";
  chart.nodes[2].id = "screen";
  chart.edges = [];
  const incomplete = JSON.stringify(chart);
  const plan = await suggest({ sourceText: incomplete, mode: "connect", prompt: "只补齐控制流" });
  expect(plan.edits).toHaveLength(3);
  expect(plan.changes[0].reason).toContain("control-flow");
  const sourceText = await preview(incomplete, plan.edits);
  const number = await suggest({ sourceText, mode: "connect", prompt: "推荐整数端口" });
  expect(number.edits).toEqual([{
    kind: "add-edge", edgeId: "count", from: { nodeId: "sensor", portId: "count-out" },
    to: { nodeId: "screen", portId: "count-in" },
  }]);
  expect(number.changes[0].reason).toContain("int");
  const partial = await preview(sourceText, number.edits);
  const text = await suggest({ sourceText: partial, mode: "connect", prompt: "Connect all compatible ports", language: "en" });
  expect(text.edits).toHaveLength(1);
  expect(text.changes[0].reason).toContain("QString");
  expect(compile(await preview(partial, text.edits)).canGenerate).toBe(true);
  await reject({ sourceText: partial, mode: "connect", prompt: "连接整数端口" }, "NO_COMPATIBLE_PORTS");
  await reject({ sourceText, mode: "connect", prompt: "sensor.count-out → screen.message-in" }, "NO_COMPATIBLE_PORTS");
  await reject({ sourceText, mode: "connect", prompt: "不要连接消息端口" }, "CONNECTION_UNCLEAR");
});

it("accepts a corrected edge only after the editor has validated its direction and type", async () => {
  const sourceText = await preview(chartText, [{ kind: "remove-edge", edgeId: "message" }]);
  const correction = {
    kind: "add-edge", edgeId: "caption", from: { nodeId: "logic", portId: "message-out" },
    to: { nodeId: "page", portId: "message-in" },
  };
  const plan = await suggest({ sourceText, mode: "connect", edits: [correction] });
  expect(plan.changes[0]).toMatchObject({ nodeIds: ["logic", "page"], edgeIds: ["caption"] });
  expect(compile(await preview(sourceText, plan.edits)).canGenerate).toBe(true);
  await reject({ sourceText, mode: "connect", edits: [{ ...correction, from: { nodeId: "logic", portId: "count-out" } }] });
  await reject({ sourceText, mode: "connect", edits: [{ ...correction, from: correction.to, to: correction.from }] });
  await reject({ sourceText, mode: "connect", edits: [{ ...correction, from: { ...correction.from, overwrite: true } }] });
  await reject({ sourceText: chartText, mode: "connect", edits: [
    { kind: "port-name", sourceIndex: 2, portIndex: 2, portId: "message-in", value: "different" },
  ] }, "QT_DATA_EDGE_RENAME_UNSUPPORTED");
});

it("reports all incident links deleted alongside a node, and resolves scalar targets in the new index space", async () => {
  const deletion = await suggest({ sourceText: chartText, mode: "modify", prompt: "删除节点 logic" });
  expect(deletion.affectedEdgeIds.sort()).toEqual(["count", "logic-page", "message", "start-logic"]);
  expect(deletion.affectedNodeIds.sort()).toEqual(["logic", "page", "start"]);
  const plan = await suggest({ sourceText: chartText, mode: "modify", edits: [
    ...deletion.edits, { kind: "node-property", sourceIndex: 1, property: "name", valueLiteral: '"Main screen"' },
  ] });
  expect(plan.changes[1].nodeIds).toEqual(["page"]);
  const revised = await preview(chartText, plan.edits);
  expect(JSON.parse(revised).nodes[1].properties.name).toBe("Main screen");
  await reject({ sourceText: chartText, mode: "modify", edits: [{ kind: "remove-node", nodeId: "logic", edgeIds: [] }] });
});

it("keeps node-only changes local and never claims to generate code", async () => {
  const add = await suggest({ sourceText: chartText, mode: "modify", prompt: "add logic module sample" });
  expect(add.affectedNodeIds).toEqual(["sample"]);
  const sourceText = await preview(chartText, add.edits);
  const rename = await suggest({ sourceText, mode: "modify", prompt: "把节点 sample 改名为 采样" });
  const renamed = await preview(sourceText, rename.edits);
  expect(JSON.parse(renamed).nodes[4].properties.name).toBe("采样");
  const deletion = await suggest({ sourceText: renamed, mode: "modify", prompt: "Delete node sample" });
  expect(deletion.edits).toEqual([{ kind: "remove-node", nodeId: "sample", edgeIds: [] }]);
  expect(JSON.parse(await preview(renamed, deletion.edits))).toEqual(JSON.parse(chartText));
  await reject({ sourceText, mode: "connect", prompt: "补齐全部连线" }, "AMBIGUOUS_PORTS");
  await reject({ sourceText, mode: "modify", prompt: "删除节点 missing" });
  await reject({ sourceText, mode: "modify", prompt: "调整一下" }, "CHANGE_UNCLEAR");
});

it("rejects malformed requests and edits outside the selected scope without returning a writable result", async () => {
  for (const options of [
    { prompt: "   " }, { prompt: "a".repeat(4097) }, { sourceText: "{" }, { language: "fr" }, { mode: "erase" },
    { edits: [] }, { edits: null }, { edits: [null] }, { edits: [draft.edits[0]] }, { edits: Array(257).fill({}) },
    { edits: [{ kind: "project-name", value: "Altered" }] },
    { edits: [{ ...draft.edits[0], role: "hidden" }] },
    { edits: [{ kind: "save", directory: "." }] },
    { sourceText: chartText, mode: "connect", edits: [{ kind: "remove-node", nodeId: "end", edgeIds: ["page-end"] }] },
    { sourceText: chartText, mode: "modify", edits: [{ kind: "node-property", sourceIndex: 1, property: "name", valueLiteral: "{}" }] },
    { sourceText: chartText, mode: "modify", edits: [{ kind: "project-name", value: "Altered" }] },
    { sourceText: chartText, mode: "modify", edits: [{ kind: "node-property", sourceIndex: 1, property: { toString: 4 }, valueLiteral: "4" }] },
    { sourceText: chartText, mode: "modify", edits: [{ kind: "node-property", sourceIndex: 1, property: "name", valueLiteral: '""' }] },
  ]) await reject(options);
});

it("refuses to overwrite non-empty charts with a model draft or accept a target-incomplete whole chart", async () => {
  await reject({ sourceText: chartText, edits: draft.edits }, "DRAFT_NOT_EMPTY");
  await reject({ edits: draft.edits.slice(0, 8) });
  await reject({ registry: { descriptors: [], trustedLocks: [] }, edits: draft.edits });
  const invalid = JSON.parse(chartText);
  invalid.nodes[0].properties.name = "";
  await reject({ sourceText: JSON.stringify(invalid), mode: "modify", prompt: "把步长改为 2" }, "SEMANTIC_INVALID");
});

const flow = (from: string, to: string, edgeId = "next"): BlueprintWireEdit => ({
  kind: "add-edge", edgeId, from: { nodeId: from, portId: "flow-out" }, to: { nodeId: to, portId: "flow-in" },
});

function partialChart(edges: string[], omit = ""): string {
  const chart = JSON.parse(chartText);
  chart.nodes = chart.nodes.filter((node: { id: string }) => node.id !== omit);
  chart.edges = chart.edges.filter((edge: { id: string }) => edges.includes(edge.id));
  return JSON.stringify(chart);
}

it.each(["", "start", "end"])("blocks a control cycle even with %s missing", async omit => {
  const sourceText = partialChart(["logic-page"], omit);
  await reject({ sourceText, mode: "connect", edits: [flow("page", "logic")] }, "QT_CONTROL_FLOW_CYCLE");
});

it("checks page successors and cycles before both endpoints of the chain exist", async () => {
  const sourceText = partialChart([], "end");
  await reject({ sourceText, mode: "connect", prompt: "page.flow-out → logic.flow-in" }, "QT_UI_PAGE_NOT_TERMINAL");
  await reject({ sourceText, mode: "modify", edits: [
    { kind: "add-node", unitId: "desktop", typeId: "org.blueprint.qt/logic-module", nodeId: "other" },
    flow("logic", "other", "out"), flow("other", "logic", "back"),
  ] }, "QT_CONTROL_FLOW_CYCLE");
});

it("rejects occupied control inputs and outputs without trusting optional connection limits", async () => {
  const loose = structuredClone(registry);
  for (const node of loose.descriptors[0].nodeDefinitions) {
    for (const port of node.ports) if (port.kind === "control") delete port.maxConnections;
  }
  const sourceText = partialChart(["start-logic", "page-end"]);
  for (const edge of [flow("start", "page"), flow("logic", "end")]) {
    await reject({ sourceText, registry: loose, mode: "connect", edits: [edge] }, "QT_CONTROL_FLOW_NOT_LINEAR");
  }
});

it("accepts missing paths and judges rewiring by the final connections", async () => {
  const sourceText = partialChart(["start-logic"], "end");
  const plan = await suggest({ sourceText, mode: "connect", edits: [
    { kind: "remove-edge", edgeId: "start-logic" }, flow("start", "page"),
  ] });
  expect(plan.affectedEdgeIds).toEqual(["start-logic", "next"]);
  await suggest({ sourceText, mode: "connect", edits: [flow("logic", "page")] });
});

it("rejects a data dependency contradicted by a fixed control link on a partial chart", async () => {
  const sourceText = partialChart([], "start");
  const data = {
    kind: "add-edge", edgeId: "value", from: { nodeId: "logic", portId: "count-out" },
    to: { nodeId: "page", portId: "count-in" },
  } as const;
  const control = flow("logic", "end");
  for (const [first, second] of [[control, data], [data, control]]) {
    const partial = await preview(sourceText, [first]);
    await reject({ sourceText: partial, mode: "connect", edits: [second] }, "QT_DATA_EDGE_NOT_DIRECT_PREDECESSOR");
  }
  await suggest({ sourceText, mode: "connect", edits: [data] });
});

it.each([
  ["zh_CN", "计数器，初始值 8，步长改为 2", "把 step 2 改成 3", "从 8 开始", "计数加 2", "计数加 3"],
  ["en", "Counter, initial value 8, step 2", "Change the step from 2 to 3", "at 8", "increment by 2", "increment by 3"],
])("resolves the starting value and the old and new steps explicitly in %s", async (language, prompt, change, start, before, after) => {
  const plan = await suggest({ prompt, language });
  expect(plan.changes[1].summary).toContain(start);
  expect(plan.changes[1].summary).toContain(before);
  const sourceText = await preview(empty, plan.edits);
  const local = await suggest({ sourceText, mode: "modify", prompt: change, language });
  expect(await preview(sourceText, local.edits)).toBe(sourceText.replace(before, after));
  await reject({ sourceText: chartText, mode: "modify", prompt: change, language }, "STEP_MISMATCH");
});

it("declines negated changes, ambiguous numbers and unsupported countdowns", async () => {
  for (const prompt of ["不要把步长改为 2", "Do not change the step to 2", "Don't change step to 2", "步长改为 3 或 4"]) {
    await reject({ sourceText: chartText, mode: "modify", prompt });
  }
  for (const prompt of ["倒计时计数器，每次点击减少1", "Countdown counter, decrease by 1 on click", "Decrement by one"]) {
    await reject({ prompt }, "COUNTER_UNSUPPORTED");
  }
  for (const prompt of ["计数器，初始值 8.5，步长 2", "Counter, initial value 8 and initial value 9"]) {
    await reject({ prompt }, "INITIAL_INVALID");
  }
});

it("does not turn a named pair or unrecognized endpoint into a request to connect every node", async () => {
  const chart = JSON.parse(chartText);
  chart.edges = [];
  const sourceText = JSON.stringify(chart);
  for (const prompt of ["连接 start 和 end", "connect start and end", "start -> end"]) {
    const pair = await suggest({ sourceText, mode: "connect", prompt });
    expect(pair.edits).toEqual([{
      kind: "add-edge", edgeId: "flow", from: { nodeId: "start", portId: "flow-out" },
      to: { nodeId: "end", portId: "flow-in" },
    }]);
  }
  await reject({ sourceText, mode: "connect", prompt: "connect start and missing" }, "CONNECTION_UNCLEAR");
  await reject({ sourceText, mode: "connect", prompt: "connect start and end and page" }, "CONNECTION_UNCLEAR");
  const explicit = await suggest({ sourceText, mode: "connect", prompt: "logic.count-out → page.count-in" });
  expect(explicit.edits).toHaveLength(1);
  expect(explicit.affectedNodeIds).toEqual(["logic", "page"]);
  const all = await suggest({ sourceText, mode: "connect", prompt: "连接所有兼容端口" });
  expect(all.edits).toHaveLength(5);
});

it.each([
  [["start", "logic", "end"]],
  [["start", "end"]],
])("connects only present control roles in order, including %j", async ids => {
  const chart = JSON.parse(chartText);
  chart.edges = [];
  chart.nodes = chart.nodes.filter((node: {id: string}) => ids.includes(node.id));
  const sourceText = JSON.stringify(chart);
  const result = await suggest({ sourceText, mode: "connect", prompt: "补齐控制流" });
  expect(result.edits).toHaveLength(ids.length - 1);
  expect(result.affectedNodeIds).toEqual(ids);
  expect(compile(await preview(sourceText, result.edits)).canGenerate).toBe(true);
});

it("reports renamed edge endpoints once, and only suggests missing links in an existing chart", async () => {
  const rename = await suggest({ sourceText: chartText, mode: "connect", edits: [
    { kind: "port-name", sourceIndex: 1, portIndex: 2, portId: "message-out", value: "title" },
    { kind: "port-name", sourceIndex: 2, portIndex: 2, portId: "message-in", value: "title" },
  ] });
  expect(rename.affectedEdgeIds).toEqual(["message"]);
  expect(rename.changes.map(change => change.edgeIds)).toEqual([["message"], ["message"]]);
  const sourceText = await preview(chartText, [...rename.edits, { kind: "remove-edge", edgeId: "count" }]);
  const links = await suggest({ sourceText, mode: "connect", prompt: "补齐所有连线" });
  expect(links.edits).toHaveLength(1);
  expect(links.affectedEdgeIds).toEqual(["count"]);
  expect(compile(await preview(sourceText, links.edits)).canGenerate).toBe(true);
});
