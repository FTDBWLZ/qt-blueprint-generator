// Suggest only. Neither a model nor the local planner can authorize a write,
// set canGenerate, or supply its own review summary.
import { createHash } from "node:crypto";
import { isDeepStrictEqual } from "node:util";
import { handleBlueprintDocumentRequest, type BlueprintWireEdit } from "./blueprint-document-protocol.js";
import { handleCompileRequest } from "./blueprint-compile.js";
import { handleReaderRequest } from "./blueprint-reader-protocol.js";
import { localPlan, type Chart, type PlanMode } from "./qt-suggestions.js";
import { QT_WIDGETS_TARGET_ID, QT_NODE_TYPE_IDS as Qt, QT_ADAPTER_DIAGNOSTIC_CODES as QtError, resolveQtDataType, resolveQtNodeKind } from "./qt-target-contract.js";
import { copyTopologyJson } from "./blueprint-topology.js";
import type { Diagnostic } from "./semantic-validator.js";
import { pipelineUnavailable, requestedPayload, workflowLimit } from "./qt-workflow.js";

interface Change {
  kind: string; summary: string; reason: string; nodeIds: string[]; edgeIds: string[];
}
interface Suggested {
  status: "suggested"; canGenerate: false;
  edits: BlueprintWireEdit[]; changes: Change[]; affectedNodeIds: string[]; affectedEdgeIds: string[];
}
interface Failure {
  status: "failed"; canGenerate: false; writeState: "not-written";
  code: string; message: string; diagnostics: readonly Diagnostic[];
}
export interface SuggestionReply {
  protocolVersion: 2; operation: "suggest"; requestId: string; canGenerate: false;
  result: Suggested | Failure | { status: "eligible"; canGenerate: false; writeState: "not-written" };
}

const object = (value: unknown): value is Record<string, unknown> =>
  value !== null && typeof value === "object" && !Array.isArray(value);

// The standard preview parses and validates the edit values. Restrict the wire
// shape as well so the editor never receives extra, unreviewed model fields.
const fields = new Map<string, string[]>([
  ["add-node", ["nodeId", "unitId", "typeId", "properties"]],
  ["remove-node", ["nodeId", "edgeIds"]],
  ["add-edge", ["edgeId", "from", "to"]],
  ["remove-edge", ["edgeId"]],
  ["node-property", ["sourceIndex", "property", "valueLiteral"]],
  ["port-name", ["sourceIndex", "portIndex", "portId", "value"]],
]);

function permitted(value: unknown, mode: PlanMode): boolean {
  if (!object(value) || typeof value.kind !== "string") return false;
  const keys = fields.get(value.kind);
  if (!keys || Object.keys(value).some(key => key !== "kind" && !keys.includes(key))) return false;
  if (mode === "draft" && value.kind !== "add-node" && value.kind !== "add-edge") return false;
  if (mode === "connect" && !["add-edge", "remove-edge", "port-name"].includes(value.kind)) return false;
  if (value.kind === "node-property") {
    return Number.isSafeInteger(value.sourceIndex) && typeof value.property === "string" &&
      typeof value.valueLiteral === "string";
  }
  if (value.kind === "add-edge") return [value.from, value.to].every(endpoint =>
    object(endpoint) && Object.keys(endpoint).every(key => key === "nodeId" || key === "portId"));
  return true;
}

type Edge = Chart["edges"][number];

// Partial chains can have gaps. Every other compiler failure still blocks
// suggested links, including unsupported port contracts and edge kinds.
const incompleteChain = new Set<string>([
  QtError.START_NODE_COUNT, QtError.END_NODE_COUNT, QtError.CONTROL_FLOW_NOT_LINEAR,
  QtError.CONTROL_FLOW_DISCONNECTED, QtError.DATA_INPUT_UNBOUND,
]);

// Without exactly one Start and End, Qt cannot walk the chain. Check only
// surviving additions in the validated final graph so rewiring stays possible.
function partialLinkConflict(chart: Chart, edits: BlueprintWireEdit[]) {
  const added = new Set(edits.flatMap(edit => edit.kind === "add-edge" ? [edit.edgeId] : []));
  if (!added.size) return;
  const types = new Map(chart.nodes.map(node => [node.id, node.typeId]));
  const groupBy = (end: "source" | "target") => {
    const groups = new Map<string, Edge[]>();
    for (const edge of chart.edges) {
      const id = edge[end].nodeId;
      const group = groups.get(id);
      if (group) group.push(edge);
      else groups.set(id, [edge]);
    }
    return groups;
  };
  const outgoing = groupBy("source"), incoming = groupBy("target");
  const closesCycle = (from: string, to: string, controlOnly: boolean) => {
    const reachable = new Set([to]);
    for (const id of reachable) {
      if (id === from) return true;
      for (const edge of outgoing.get(id) ?? []) {
        if (!controlOnly || edge.kind === "control") reachable.add(edge.target.nodeId);
      }
    }
    return false;
  };
  for (const edge of chart.edges) {
    if (!added.has(edge.id)) continue;
    const from = edge.source.nodeId, to = edge.target.nodeId;
    const outputs = outgoing.get(from)!, inputs = incoming.get(to)!;
    const conflict = (code: string) => ({ code, path: `/edges/${edge.id}` });
    if (edge.kind === "control") {
      if (closesCycle(from, to, true)) return conflict(QtError.CONTROL_FLOW_CYCLE);
      if (resolveQtNodeKind(types.get(from) ?? "") === "UiPage" && types.get(to) !== Qt.End) return conflict(QtError.UI_PAGE_NOT_TERMINAL);
      const otherControl = (candidate: Edge) => candidate !== edge && candidate.kind === "control";
      if (outputs.some(otherControl) || inputs.some(otherControl)) return conflict(QtError.CONTROL_FLOW_NOT_LINEAR);
    }
    // Data requires the same immediate predecessor, even if the corresponding
    // control edge will be added later. Multiple data ports may share a pair.
    if (outputs.some(other => other.target.nodeId !== to) || inputs.some(other => other.source.nodeId !== from) ||
        closesCycle(from, to, false)) return conflict(QtError.DATA_EDGE_NOT_DIRECT_PREDECESSOR);
  }
}

const unique = (ids: string[]) => [...new Set(ids)];
function label(value: unknown): string {
  const text = JSON.stringify(value) ?? "—";
  return text.length > 128 ? text.slice(0, 127) + "…" : text;
}

// Resolve sourceIndex in transaction order, including removals earlier in the
// same batch. Descriptions and port types come from validated documents.
function describe(before: Chart, after: Chart, edits: BlueprintWireEdit[], zh: boolean): Change[] {
  const ids = before.nodes.map(node => node.id);
  const values = new Map<string, unknown>();
  const oldNodes = new Map(before.nodes.map(node => [node.id, node]));
  const nodes = new Map(after.nodes.map(node => [node.id, node]));
  const edges = new Map<string, Omit<Edge, "kind">>(before.edges.map(edge => [edge.id, edge]));
  const t = (en: string, cn: string) => zh ? cn : en;
  return edits.map(edit => {
    const change = (summary: string, reason: string, nodeIds: string[], edgeIds: string[] = []): Change =>
      ({ kind: edit.kind, summary, reason, nodeIds: unique(nodeIds), edgeIds });
    switch (edit.kind) {
      case "add-node": {
        ids.push(edit.nodeId);
        const node = nodes.get(edit.nodeId);
        const properties = node?.properties;
        const name = object(properties) ? label(properties.name) : edit.nodeId;
        const description = object(properties) && typeof properties.description === "string"
          ? "  ·  " + label(properties.description) : "";
        return change(t("Add ", "添加 ") + name + " (" + edit.nodeId + ")" + description,
          t("Declared type ", "声明类型 ") + edit.typeId, [edit.nodeId]);
      }
      case "remove-node": {
        ids.splice(ids.indexOf(edit.nodeId), 1);
        const related = [edit.nodeId];
        for (const edgeId of edit.edgeIds) {
          const edge = edges.get(edgeId)!;
          related.push(edge.source.nodeId, edge.target.nodeId);
          edges.delete(edgeId);
        }
        return change(t("Remove node ", "删除节点 ") + edit.nodeId,
          t("Also removes incident links", "一并删除关联连线") + " (" + edit.edgeIds.length + ")",
          related, [...edit.edgeIds]);
      }
      case "add-edge": case "remove-edge": {
        const add = edit.kind === "add-edge";
        const edge = add ? { id: edit.edgeId, source: edit.from, target: edit.to } : edges.get(edit.edgeId)!;
        if (add) edges.set(edge.id, edge); else edges.delete(edge.id);
        const { source, target } = edge;
        const node = (add ? nodes : oldNodes).get(source.nodeId);
        const port = node?.ports.find(candidate => candidate.id === source.portId);
        const kinds = port?.kind === "control" ? t("Control flow", "控制流") : t("Data", "数据");
        const reason = add ? kinds + t(" output → input, ", "输出 → 输入，") + (port?.typeId ?? t("declared types", "已声明的类型"))
          : t("Disconnect the indicated ports", "断开指定端口");
        return change(t(add ? "Connect " : "Disconnect ", add ? "连接 " : "断开 ") +
          source.nodeId + "." + source.portId + " → " + target.nodeId + "." + target.portId, reason,
          [source.nodeId, target.nodeId], [edge.id]);
      }
      case "node-property": case "port-name": {
        const id = ids[edit.sourceIndex];
        const old = oldNodes.get(id);
        const field = edit.kind === "node-property" ? edit.property : edit.portId;
        const original = edit.kind === "node-property"
          ? (object(old?.properties) ? old.properties[edit.property] : undefined)
          : old?.ports[edit.portIndex]?.name;
        const next = edit.kind === "node-property" ? JSON.parse(edit.valueLiteral) : edit.value;
        const key = JSON.stringify([id, edit.kind, field]);
        const previous = values.has(key) ? values.get(key) : original;
        values.set(key, next);
        const affected = edit.kind === "port-name" ? [...edges.values()].filter(edge =>
          (edge.source.nodeId === id && edge.source.portId === edit.portId) ||
          (edge.target.nodeId === id && edge.target.portId === edit.portId)).map(edge => edge.id) : [];
        return change(id + "." + field + "  " + label(previous) + " → " + label(next),
          t("Edit the declared field without replacing the node", "只改声明字段，保留原节点"), [id], affected);
      }
      default: throw new Error("Unsupported suggestion edit");
    }
  });
}

export async function handleSuggestionRequest(input: unknown): Promise<SuggestionReply> {
  const requestId = object(input) && typeof input.requestId === "string" ? input.requestId.slice(0, 256) : "";
  const envelope = { protocolVersion: 2, requestId, operation: "suggest", canGenerate: false } as const;
  const zh = object(input) && input.language === "zh_CN";
  const fail = (code: string, message: string, diagnostics?: readonly Diagnostic[]): SuggestionReply => ({
    ...envelope, result: {
      status: "failed", code, message, canGenerate: false, writeState: "not-written",
      diagnostics: diagnostics?.length ? diagnostics.map(d => ({ code: d.code, severity: "error", message, path: d.path }))
        : [{ code, message, severity: "error", path: "/request" }],
    },
  });
  if (!object(input) || input.protocolVersion !== 2 || input.operation !== "suggest" ||
      !requestId || input.requestId !== requestId ||
      (input.language !== "en" && input.language !== "zh_CN" && input.language !== undefined) ||
      (input.mode !== "draft" && input.mode !== "connect" && input.mode !== "modify") ||
      typeof input.sourceText !== "string" || typeof input.prompt !== "string" ||
      ("preflight" in input && (input.preflight !== true || "edits" in input)) ||
      !input.prompt.trim() || input.prompt.length > 4096) {
    return fail("PROTOCOL_INVALID", zh ? "请指定操作并输入 1 至 4096 个字符。" : "Choose a mode and enter 1 to 4096 characters.");
  }
  const { registry, sourceText, mode } = input;
  const source = handleReaderRequest({ protocolVersion: 1, requestId, sourceText, registry });
  if (source.status !== "read") return fail(source.diagnostics[0]?.code ?? "SOURCE_REJECTED",
    zh ? "请检查蓝图和插件声明。" : "Check the blueprint and plugin declarations.", source.diagnostics);
  const chart = source.document as unknown as Chart;
  if (chart.units.length !== 1 || chart.units[0].targetId !== QT_WIDGETS_TARGET_ID) {
    return fail("UNSUPPORTED_TARGET", zh ? "请选择仅有一个单元的 Qt Widgets 工程。" : "Choose a single-unit Qt Widgets project.");
  }
  if (mode === "draft" && (chart.nodes.length || chart.edges.length)) {
    return fail("DRAFT_NOT_EMPTY", zh ? "草案需要空画布。请新建工程或改用局部修改。" : "A draft requires an empty chart. Create a project or choose a local change.");
  }
  const invalid = () => fail("INVALID_EDIT", zh ? "请检查操作类型、编辑字段和范围。" : "Check edit kinds, fields and scope.");
  const prompt = input.prompt.trim();
  // Check declared ports, not just the presence of a type in the registry.
  // A legacy or independently supplied library may advertise a different set.
  const requested = mode === "draft" ? requestedPayload(prompt) : undefined;
  const types = new Set<string>();
  let hasOutput = false, hasPageInput = false;
  if (object(registry) && Array.isArray(registry.descriptors)) {
    for (const descriptor of registry.descriptors) {
      if (!object(descriptor) || !Array.isArray(descriptor.nodeDefinitions)) continue;
      for (const node of descriptor.nodeDefinitions) {
        if (!object(node) || typeof node.typeId !== "string") continue;
        types.add(node.typeId);
        if (!requested || !Array.isArray(node.ports)) continue;
        for (const port of node.ports) {
          if (!object(port) || port.kind !== "data" || typeof port.typeId !== "string"
              || resolveQtDataType(port.typeId)?.qtType !== requested.type) continue;
          const role = resolveQtNodeKind(node.typeId);
          if (role === "LogicModule" && port.direction === "out") hasOutput = true;
          if (role === "UiPage" && port.direction === "in") hasPageInput = true;
        }
      }
    }
  }
  if (requested && (!hasOutput || !hasPageInput)) {
    const issue = pipelineUnavailable(zh);
    return fail(issue.code, issue.message);
  }
  const planLocally = () => localPlan(chart, mode, prompt, zh, types);
  // Check the same hard limits before payment and again on the reply.
  // Ambiguous requests can still be clarified by the provider.
  const limit = workflowLimit(prompt, zh, mode === "connect");
  if (input.preflight === true) {
    if (limit?.code === "UNSUPPORTED_WORKFLOW") return fail(limit.code, limit.message);
    return { ...envelope, result: { status: "eligible", canGenerate: false, writeState: "not-written" } };
  }
  let plan: unknown;
  if ("edits" in input) {
    if (!Array.isArray(input.edits) || !input.edits.length || input.edits.length > 256) return invalid();
    try { plan = copyTopologyJson(input.edits); } catch { return invalid(); }
    if (limit?.code === "UNSUPPORTED_WORKFLOW") {
      // A gated offline draft may still be rewired manually. Compare all
      // node declarations to the locally computed, page-only responsibilities.
      // No change to a startup task can pass this exception.
      const local = planLocally();
      const fixedEdits = (items: unknown[]) => mode === "draft"
        ? items.filter(item => !object(item) || item.kind !== "add-edge") : items;
      if (!Array.isArray(local) || !Array.isArray(plan) ||
          !isDeepStrictEqual(fixedEdits(plan), copyTopologyJson(fixedEdits(local)))) return fail(limit.code, limit.message);
    }
  } else {
    const local = planLocally();
    if (!Array.isArray(local)) return fail(local.code, local.message);
    plan = local;
  }
  if (!Array.isArray(plan) || !plan.every(edit => permitted(edit, mode))) return invalid();
  const preview = await handleBlueprintDocumentRequest({ protocolVersion: 2, operation: "preview", requestId, registry, sourceText, edits: plan });
  const result = preview.result;
  if (result.status !== "prepared" || !result.readResult.semanticValid) {
    const diagnostics = "diagnostics" in result ? result.diagnostics : [];
    return fail(result.status === "failed" ? result.code : "SEMANTIC_INVALID",
      zh ? "编辑未通过校验。请检查节点、端口、类型和属性。" : "Validation failed. Check nodes, port directions, types and properties.", diagnostics);
  }
  const after = result.readResult.document as unknown as Chart;
  const edits = plan as BlueprintWireEdit[];
  // A full draft must also form a complete, compilable Qt chain. Incomplete
  // projects can still be repaired incrementally with connect and modify.
  if (mode === "draft" || plan.some(edit => ["port-name", "add-edge"].includes(edit.kind))) {
    const expectedSha256 = createHash("sha256").update(result.sourceText).digest("hex");
    const compiled = handleCompileRequest({
      protocolVersion: 2, operation: "compile", requestId, registry, sourceText: result.sourceText, expectedSha256,
    });
    if (compiled.result.status === "compiled" && requested) {
      const page = compiled.result.targetIR.body.executionSteps.find(step => step.kind === "UiPage");
      if (!page?.inputBindings.some(port => port.qtType === requested.type)) {
        return fail("UNSUPPORTED_WORKFLOW", zh ? "草案的页面没有收到指定类型 " + requested.type + "，请核对端口。" :
          "The page does not receive the requested type " + requested.type + ". Check the ports.");
      }
    }
    if (compiled.result.status === "failed") {
      if (mode === "draft" || (!("edits" in input) && mode === "modify" && edits.some(edit => edit.kind === "add-edge"))) return fail(compiled.result.code,
        zh ? "草案不完整。请检查从开始到结束的控制流和数据绑定。" :
          "Incomplete draft. Check the start-to-end control path and data bindings.", compiled.result.diagnostics);
      const diagnostics = compiled.result.diagnostics.filter(d => !incompleteChain.has(d.code));
      const message = zh ? "Qt 无法使用这组连接。请检查端口名称、类型及控制流方向。" :
        "Qt cannot use these links. Check port names, types and control flow.";
      if (!diagnostics.length) {
        const conflict = partialLinkConflict(after, edits);
        if (conflict) diagnostics.push({ ...conflict, severity: "error", message });
      }
      if (diagnostics.length) return fail(diagnostics[0].code, message, diagnostics);
    }
  }
  if (sourceText === result.sourceText) {
    return fail("NO_CHANGE", zh ? "建议与原图相同。" : "The chart already matches the suggestion.");
  }
  const changes = describe(chart, after, edits, zh);
  return { ...envelope, result: {
    status: "suggested", canGenerate: false, edits, changes,
    affectedNodeIds: unique(changes.flatMap(change => change.nodeIds)),
    affectedEdgeIds: unique(changes.flatMap(change => change.edgeIds)),
  } };
}
