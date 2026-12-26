import { readFileSync } from "node:fs";
import { expect, it, vi } from "vitest";
import { PluginRegistry } from "./plugin-registry.js";
import { prepareBlueprintEdits, blueprintEditTargets, type BlueprintEdit } from "./blueprint-document-editor.js";
import { readBlueprintDocument } from "./blueprint-document-reader.js";
import {
  appendArrayItemRange,
  applyTextRanges,
  arrayRemovalRanges,
  copyTopologyJson,
  declaredPropertyDefaults,
  declaredStaticPorts,
  serializeTopologyJson,
} from "./blueprint-topology.js";
import { indexJsonValueSpans } from "./json-value-spans.js";

const exampleBundle = (): any => JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/trust.json", import.meta.url), "utf8"));
const exampleRegistry = () => {
  const bundle = exampleBundle();
  const registry = new PluginRegistry();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  return { registry, bundle };
};
const emptyDocument = (bundle: any) => ({
  schemaVersion: 2,
  projectId: "example",
  projectName: "Example",
  pluginLocks: bundle.trustedLocks.map((lock: any) => ({ ...lock })),
  units: [{ id: "main", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
  nodes: [],
  edges: [],
  channels: [],
  driverBindings: [],
  extensions: {},
});
const prepared = (result: ReturnType<typeof prepareBlueprintEdits>) => {
  expect(result.status).toBe("prepared");
  if (result.status !== "prepared") throw new Error(JSON.stringify(result));
  return result;
};
const failed = (result: ReturnType<typeof prepareBlueprintEdits>, code?: string) => {
  expect(result.status).toBe("failed");
  if (result.status !== "failed") throw new Error("Expected failed edit");
  if (code) expect(result.code).toBe(code);
  expect(result).not.toHaveProperty("sourceText");
  expect(result).not.toHaveProperty("readResult");
  return result;
};

it("extracts only explicit root property defaults and static port declarations", () => {
  const { registry } = exampleRegistry();
  const logic = registry.getNode("org.blueprint.qt/logic-module", "1.0.0-draft.1")!.declaration;
  expect(declaredPropertyDefaults(logic.propertiesSchema)).toEqual({
    name: "Logic Module",
    description: "Produce a message and count",
  });
  expect(declaredStaticPorts(logic)).toEqual([
    { id: "flow-in", name: "Flow", direction: "in", kind: "control", typeId: "org.blueprint.core/control-flow@1" },
    { id: "flow-out", name: "Flow", direction: "out", kind: "control", typeId: "org.blueprint.core/control-flow@1" },
    { id: "message-out", name: "message", direction: "out", kind: "data", typeId: "org.blueprint.qt/QString@1" },
    { id: "count-out", name: "count", direction: "out", kind: "data", typeId: "org.blueprint.qt/int@1" },
  ]);
  expect(declaredPropertyDefaults(true)).toEqual({});
  expect(declaredPropertyDefaults({ type: "object", properties: { undeclaredType: { type: "string" } } })).toEqual({});
  expect(declaredPropertyDefaults({ type: "object", patternProperties: { "^x$": { default: "no" } } })).toEqual({});
});

it("copies and serializes nested JSON edits safely, preserving negative zero and key order", () => {
  const source = JSON.parse('{"a":1,"__proto__":{"kept":true},"arr":[null,false,"x",{"b":-0}]}');
  const copied = copyTopologyJson(source);
  expect(Object.hasOwn(copied as object, "__proto__")).toBe(true);
  expect(({} as any).kept).toBeUndefined();
  expect(serializeTopologyJson(copied)).toBe('{"a":1,"__proto__":{"kept":true},"arr":[null,false,"x",{"b":-0}]}');
  expect(serializeTopologyJson({ a: [1, 2], b: { c: true } })).toBe('{"a":[1,2],"b":{"c":true}}');
  const cyclic: any = {}; cyclic.self = cyclic;
  expect(() => copyTopologyJson(cyclic)).toThrow(/acyclic/);
  expect(() => copyTopologyJson({ bad: NaN })).toThrow(/finite/);
  expect(() => serializeTopologyJson({ bad: Infinity })).toThrow(/finite/);
});

it("adds nodes from registry defaults and static ports, merging provided properties", () => {
  const { registry, bundle } = exampleRegistry();
  const source = JSON.stringify(emptyDocument(bundle));
  const result = prepared(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main",
      properties: { description: "Custom description" } },
    { kind: "node-property", sourceIndex: 1, property: "description", value: "Edited description" },
  ], registry));
  const document = JSON.parse(result.sourceText);
  expect(document.nodes.map((node: any) => node.id)).toEqual(["start", "logic"]);
  expect(document.nodes[0]).toMatchObject({
    unitId: "main", typeId: "org.blueprint.qt/start", nodeDefinitionVersion: "1.0.0-draft.1",
    properties: { name: "Start" },
    ports: [{ id: "flow-out", name: "Flow", direction: "out", kind: "control", typeId: "org.blueprint.core/control-flow@1" }],
  });
  expect(document.nodes[1].properties).toEqual({ name: "Logic Module", description: "Edited description" });
  expect(document.nodes[1].ports).toHaveLength(4);
  expect(Object.keys(document.nodes[1].ports[0])).toEqual(["id", "name", "direction", "kind", "typeId"]);
  expect(result.readResult.semanticValid).toBe(true);
  expect(blueprintEditTargets(result.readResult, registry).nodes[1].properties.map(p => p.property)).toEqual(["name", "description"]);
});

it("does not synthesize undeclared properties for boolean schemas", () => {
  const bundle = exampleBundle();
  for (const definition of bundle.descriptors[0].nodeDefinitions) definition.propertiesSchema = true;
  const registry = new PluginRegistry();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  const source = JSON.stringify(emptyDocument(bundle));
  const result = prepared(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
  ], registry));
  const node = JSON.parse(result.sourceText).nodes[0];
  expect(node.properties).toEqual({});
  expect(blueprintEditTargets(result.readResult, registry).nodes[0].properties).toEqual([]);
});

it.each([
  [{ type: "object", properties: { name: { type: "string" } }, required: ["name"], additionalProperties: false }, "missing required default"],
  [{ type: "object", properties: { name: { type: "string", default: "ok" } }, required: ["name"], additionalProperties: false }, "valid"],
])("validates add-node properties against the declared schema: %j", (propertiesSchema, label) => {
  const bundle = exampleBundle();
  bundle.descriptors[0].nodeDefinitions[0].propertiesSchema = propertiesSchema;
  const registry = new PluginRegistry();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  const source = JSON.stringify(emptyDocument(bundle));
  if (label === "valid") {
    const result = prepared(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry));
    expect(JSON.parse(result.sourceText).nodes[0].properties).toEqual({ name: "ok" });
  } else {
    const result = failed(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry), "PROPERTY_CONTRACT");
    expect(result.diagnostics.map(d => d.code)).toEqual(expect.arrayContaining(["NODE_PROPERTIES", "PROPERTY_CONTRACT"]));
  }
});

it("rejects invalid, non-object and schema-violating supplied properties atomically", () => {
  const { registry, bundle } = exampleRegistry();
  const source = JSON.stringify(emptyDocument(bundle));
  failed(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main", properties: [] as any }], registry), "INVALID_EDIT");
  failed(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main", properties: { extra: 1 } }], registry), "PROPERTY_CONTRACT");
  failed(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main", properties: { name: "" } },
  ], registry), "PROPERTY_CONTRACT");
});

it("rejects unknown or ambiguous types, unavailable units, missing/inexact locks and duplicate IDs", () => {
  const { registry, bundle } = exampleRegistry();
  const source = JSON.stringify(emptyDocument(bundle));
  failed(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/missing", unitId: "main" }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/start", unitId: "other" }], registry), "TARGET_UNAVAILABLE");

  const ambiguous = exampleBundle();
  const start = structuredClone(ambiguous.descriptors[0].nodeDefinitions[0]);
  start.nodeDefinitionVersion = "2.0.0";
  ambiguous.descriptors[0].nodeDefinitions.push(start);
  ambiguous.descriptors[0].targets[0].supportedNodeDefinitions.push({ typeId: start.typeId, nodeDefinitionVersion: "2.0.0" });
  ambiguous.descriptors[0].manifest.nodeTypes = [...new Set(ambiguous.descriptors[0].manifest.nodeTypes)];
  const ambiguousRegistry = new PluginRegistry();
  expect(ambiguousRegistry.register(ambiguous.descriptors, ambiguous.trustedLocks).diagnostics).toEqual([]);
  failed(prepareBlueprintEdits(JSON.stringify(emptyDocument(ambiguous)), [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], ambiguousRegistry), "TARGET_UNAVAILABLE");

  const missingLock = emptyDocument(bundle); missingLock.pluginLocks = [];
  failed(prepareBlueprintEdits(JSON.stringify(missingLock), [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry), "TARGET_UNAVAILABLE");
  const duplicateLock = emptyDocument(bundle); duplicateLock.pluginLocks.push({ ...duplicateLock.pluginLocks[0] });
  failed(prepareBlueprintEdits(JSON.stringify(duplicateLock), [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry), "TARGET_UNAVAILABLE");
  const wrongLock = emptyDocument(bundle); wrongLock.pluginLocks[0].sha256 = "0".repeat(64);
  failed(prepareBlueprintEdits(JSON.stringify(wrongLock), [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry), "TARGET_UNAVAILABLE");

  const withNode = prepared(prepareBlueprintEdits(source, [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry));
  failed(prepareBlueprintEdits(withNode.sourceText, [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/end", unitId: "main" }], registry), "TARGET_UNAVAILABLE");
});

it("supports only single-unit topology edits and rejects unsupported node targets", () => {
  const { registry, bundle } = exampleRegistry();
  const multi = emptyDocument(bundle);
  multi.units.push({ id: "peer", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} });
  failed(prepareBlueprintEdits(JSON.stringify(multi), [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" }], registry), "TARGET_UNAVAILABLE");

  const unsupported = exampleBundle();
  unsupported.descriptors[0].nodeDefinitions[0].supportedTargets = [];
  unsupported.descriptors[0].targets[0].supportedNodeDefinitions = unsupported.descriptors[0].targets[0].supportedNodeDefinitions.filter((ref: any) => ref.typeId !== "org.blueprint.qt/start");
  const unsupportedRegistry = new PluginRegistry();
  expect(unsupportedRegistry.register(unsupported.descriptors, unsupported.trustedLocks).diagnostics).toEqual([]);
  const unsupportedFailure = failed(prepareBlueprintEdits(JSON.stringify(emptyDocument(unsupported)), [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
  ], unsupportedRegistry), "CANDIDATE_REJECTED");
  expect(unsupportedFailure.diagnostics.map(d => d.code)).toContain("NODE_TARGET_UNSUPPORTED");
});

it("requires exact locks for the node provider's and unit target's transitive dependency closure", () => {
  const { registry, bundle } = exampleRegistry();
  const document = emptyDocument(bundle);
  // org.blueprint.qt depends on org.blueprint.core; dropping the core lock must fail through registry diagnostics.
  document.pluginLocks = document.pluginLocks.filter((lock: any) => lock.pluginId !== "org.blueprint.core");
  const failure = failed(prepareBlueprintEdits(JSON.stringify(document), [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
  ], registry), "CANDIDATE_REJECTED");
  expect(failure.diagnostics.map(d => d.code)).toContain("DEPENDENCY_LOCK_MISSING");
  expect(failure.diagnostics).toContainEqual(expect.objectContaining({ code: "DEPENDENCY_LOCK_MISSING", pluginId: "org.blueprint.core" }));

  // A transitive dependency chain requires locks at every layer.
  const chain = exampleBundle();
  chain.descriptors.push({
    descriptorVersion: "1.0-draft",
    manifest: {
      manifestVersion: "1.0-draft", pluginId: "org.blueprint.extra", package: "extra-plugin",
      version: "0.1.0", pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2],
      nodeTypes: [], targets: [], capabilities: [], dependencies: [],
    },
    nodeDefinitions: [], types: [], targets: [], bridges: [],
  });
  chain.descriptors.find((descriptor: any) => descriptor.manifest.pluginId === "org.blueprint.core")
    .manifest.dependencies = [{ pluginId: "org.blueprint.extra", version: "0.1.0" }];
  chain.trustedLocks.push({
    pluginId: "org.blueprint.extra", package: "extra-plugin", version: "0.1.0",
    sha256: "c".repeat(64), pluginApiVersion: "1.0-draft",
  });
  const chainRegistry = new PluginRegistry();
  expect(chainRegistry.register(chain.descriptors, chain.trustedLocks).diagnostics).toEqual([]);
  const chainDocument = emptyDocument(chain);
  chainDocument.pluginLocks = chainDocument.pluginLocks.filter((lock: any) => lock.pluginId !== "org.blueprint.extra");
  const transitiveFailure = failed(prepareBlueprintEdits(JSON.stringify(chainDocument), [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
  ], chainRegistry), "CANDIDATE_REJECTED");
  expect(transitiveFailure.diagnostics).toContainEqual(expect.objectContaining({ code: "DEPENDENCY_LOCK_MISSING", pluginId: "org.blueprint.extra" }));
});

it("builds a graph with add-edge, derives kind, and keeps incomplete graphs editable", () => {
  const { registry, bundle } = exampleRegistry();
  const source = JSON.stringify(emptyDocument(bundle));
  const nodes = prepared(prepareBlueprintEdits(source, ["start", "logic-module", "ui-page", "end"].map(type => ({
    kind: "add-node" as const, nodeId: type, typeId: "org.blueprint.qt/" + type, unitId: "main",
  })), registry));
  expect(JSON.parse(nodes.sourceText).nodes).toHaveLength(4);
  const edges = prepared(prepareBlueprintEdits(nodes.sourceText, [
    { kind: "add-edge", edgeId: "first", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "logic-module", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "second", from: { nodeId: "logic-module", portId: "flow-out" }, to: { nodeId: "ui-page", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "last", from: { nodeId: "ui-page", portId: "flow-out" }, to: { nodeId: "end", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "text", from: { nodeId: "logic-module", portId: "message-out" }, to: { nodeId: "ui-page", portId: "message-in" } },
    { kind: "add-edge", edgeId: "number", from: { nodeId: "logic-module", portId: "count-out" }, to: { nodeId: "ui-page", portId: "count-in" } },
  ], registry));
  const document = JSON.parse(edges.sourceText);
  expect(document.edges.map((edge: any) => [edge.id, edge.kind])).toEqual([
    ["first", "control"], ["second", "control"], ["last", "control"], ["text", "data"], ["number", "data"],
  ]);
  expect(edges.readResult.semanticValid).toBe(true);
});

it("rejects edge direction, kind, type, endpoint identity and ambiguous references", () => {
  const { registry, bundle } = exampleRegistry();
  const base = prepared(prepareBlueprintEdits(JSON.stringify(emptyDocument(bundle)), [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
    { kind: "add-node", nodeId: "page", typeId: "org.blueprint.qt/ui-page", unitId: "main" },
  ], registry)).sourceText;
  failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-in" }, to: { nodeId: "page", portId: "flow-in" } }], registry), "CANDIDATE_REJECTED");
  const directionFailure = failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-in" }, to: { nodeId: "page", portId: "flow-in" } }], registry));
  expect(directionFailure.diagnostics.map(d => d.code)).toContain("PORT_DIRECTION");
  const kindFailure = failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-out" }, to: { nodeId: "page", portId: "message-in" } }], registry));
  expect(kindFailure.diagnostics.map(d => d.code)).toContain("EDGE_KIND");
  const typeFailure = failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "message-out" }, to: { nodeId: "page", portId: "count-in" } }], registry));
  expect(typeFailure.diagnostics.map(d => d.code)).toContain("EDGE_TYPE");
  failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "missing", portId: "flow-out" }, to: { nodeId: "page", portId: "flow-in" } }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(base, [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-out" }, to: { nodeId: "page", portId: "missing" } }], registry), "TARGET_UNAVAILABLE");

  const duplicateNodes = JSON.parse(base);
  duplicateNodes.nodes.push(structuredClone(duplicateNodes.nodes[1]));
  failed(prepareBlueprintEdits(JSON.stringify(duplicateNodes), [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-out" }, to: { nodeId: "page", portId: "flow-in" } }], registry), "TARGET_UNAVAILABLE");
  const duplicatePorts = JSON.parse(base);
  duplicatePorts.nodes[1].ports.push(structuredClone(duplicatePorts.nodes[1].ports[1]));
  failed(prepareBlueprintEdits(JSON.stringify(duplicatePorts), [{ kind: "add-edge", edgeId: "bad", from: { nodeId: "logic", portId: "flow-out" }, to: { nodeId: "page", portId: "flow-in" } }], registry), "TARGET_UNAVAILABLE");
});

it("enforces declared port maximum cardinality without duplicating semantic rules", () => {
  const descriptors = JSON.parse(readFileSync(new URL("../../tests/fixtures/plugin-descriptors/descriptors.json", import.meta.url), "utf8"));
  const pins = [
    { pluginId: "org.example.pipeline", package: "pipeline-plugin", version: "1.2.0", sha256: "a".repeat(64), pluginApiVersion: "1.0-draft" },
    { pluginId: "org.example.math", package: "math-plugin", version: "2.0.0", sha256: "b".repeat(64), pluginApiVersion: "1.0-draft" },
  ];
  const registry = new PluginRegistry();
  expect(registry.register(descriptors, pins).diagnostics).toEqual([]);
  const document = JSON.parse(readFileSync(new URL("../../tests/fixtures/plugin-descriptors/blueprint.json", import.meta.url), "utf8"));
  document.units = document.units.filter((unit: any) => unit.id === "main");
  document.nodes = document.nodes.filter((node: any) => node.unitId === "main");
  document.channels = [];
  document.driverBindings = [];
  const source = JSON.stringify(document);
  // The fixture already has one consumer connected; source.out declares maxConnections: 2.
  const second = prepared(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "consumer2", typeId: "org.example.math/consumer", unitId: "main" },
    { kind: "add-edge", edgeId: "value-2", from: { nodeId: "source", portId: "out" }, to: { nodeId: "consumer2", portId: "in" } },
  ], registry));
  const third = failed(prepareBlueprintEdits(second.sourceText, [
    { kind: "add-node", nodeId: "consumer3", typeId: "org.example.math/consumer", unitId: "main" },
    { kind: "add-edge", edgeId: "value-3", from: { nodeId: "source", portId: "out" }, to: { nodeId: "consumer3", portId: "in" } },
  ], registry), "CANDIDATE_REJECTED");
  expect(third.diagnostics.map(d => d.code)).toContain("PORT_CARDINALITY");
});

it("appends in order, removes edges and nodes with exact incident sets, and compacts arrays", () => {
  // This removal scenario includes a self-loop in addition to the Qt chain.
  const bundle = exampleBundle();
  const logic = bundle.descriptors[0].nodeDefinitions.find((d: any) => d.typeId === "org.blueprint.qt/logic-module");
  for (const port of logic.ports) if (port.kind === "control") port.maxConnections = 2;
  const registry = new PluginRegistry();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  const start = JSON.stringify(emptyDocument(bundle), null, 2);
  const built = prepared(prepareBlueprintEdits(start, [
    { kind: "add-node", nodeId: "a", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "b", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
    { kind: "add-node", nodeId: "c", typeId: "org.blueprint.qt/end", unitId: "main" },
    { kind: "add-edge", edgeId: "ab", from: { nodeId: "a", portId: "flow-out" }, to: { nodeId: "b", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "bc", from: { nodeId: "b", portId: "flow-out" }, to: { nodeId: "c", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "self", from: { nodeId: "b", portId: "flow-out" }, to: { nodeId: "b", portId: "flow-in" } },
  ], registry));
  expect(JSON.parse(built.sourceText).nodes.map((n: any) => n.id)).toEqual(["a", "b", "c"]);
  const removedEdge = prepared(prepareBlueprintEdits(built.sourceText, [{ kind: "remove-edge", edgeId: "self" }], registry));
  expect(JSON.parse(removedEdge.sourceText).edges.map((e: any) => e.id)).toEqual(["ab", "bc"]);
  failed(prepareBlueprintEdits(removedEdge.sourceText, [{ kind: "remove-node", nodeId: "b", edgeIds: ["ab"] }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(removedEdge.sourceText, [{ kind: "remove-node", nodeId: "b", edgeIds: ["ab", "bc", "extra"] }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(removedEdge.sourceText, [{ kind: "remove-node", nodeId: "b", edgeIds: ["ab", "ab"] }], registry), "INVALID_EDIT");
  const removedNode = prepared(prepareBlueprintEdits(removedEdge.sourceText, [{ kind: "remove-node", nodeId: "b", edgeIds: ["bc", "ab"] }], registry));
  expect(JSON.parse(removedNode.sourceText).nodes.map((n: any) => n.id)).toEqual(["a", "c"]);
  expect(JSON.parse(removedNode.sourceText).edges).toEqual([]);
  const removedAll = prepared(prepareBlueprintEdits(removedNode.sourceText, [
    { kind: "remove-node", nodeId: "a", edgeIds: [] },
    { kind: "remove-node", nodeId: "c", edgeIds: [] },
  ], registry));
  expect(JSON.parse(removedAll.sourceText).nodes).toEqual([]);
  expect(removedAll.sourceText).toContain('"nodes": []');
  expect(removedAll.sourceText).toContain('"edges": []');
  failed(prepareBlueprintEdits(removedAll.sourceText, [{ kind: "remove-edge", edgeId: "missing" }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(removedEdge.sourceText, [{ kind: "remove-edge", edgeId: "ab" }, { kind: "remove-edge", edgeId: "ab" }], registry), "TARGET_UNAVAILABLE");
});

it("preserves untouched bytes, CRLF and opaque data across insert and removal spans", () => {
  const { registry, bundle } = exampleRegistry();
  const built = prepared(prepareBlueprintEdits(JSON.stringify(emptyDocument(bundle)), [
    { kind: "add-node", nodeId: "a", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "b", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
  ], registry));
  const document = JSON.parse(built.sourceText);
  document.opaque = { keep: "原样 😀", list: [1, null, { x: -0.5 }] };
  document.nodes[1].futureNode = { note: "保留" };
  document.extensions = { "org.example": { escaped: "line\\n\\u0041" } };
  const source = JSON.stringify(document, null, 2)
    .replaceAll("\n", "\r\n")
    .replace('"keep": "原样 😀"', '"ke\\u0065p": "原样 😀"')
    .replace('"id": "a"', '"i\\u0064": "a"')
    .replace('"name": "Logic Module"', '"name": "Lo\\u0067ic Module"');
  const added = prepared(prepareBlueprintEdits(source, [
    { kind: "add-edge", edgeId: "ab", from: { nodeId: "a", portId: "flow-out" }, to: { nodeId: "b", portId: "flow-in" } },
    { kind: "remove-node", nodeId: "a", edgeIds: ["ab"] },
  ], registry));
  const afterRemove = JSON.parse(added.sourceText);
  expect(afterRemove.nodes.map((n: any) => n.id)).toEqual(["b"]);
  expect(afterRemove.nodes[0]).toMatchObject({ futureNode: { note: "保留" } });
  expect(afterRemove.opaque).toEqual({ keep: "原样 😀", list: [1, null, { x: -0.5 }] });
  expect(added.sourceText).toContain('"ke\\u0065p": "原样 😀"');
  expect(added.sourceText).toContain('"Lo\\u0067ic Module"');
  expect(added.sourceText).toContain('"note": "保留"');
  expect(added.sourceText).toContain('"escaped": "line\\\\n\\\\u0041"');
  expect(added.sourceText).toContain("\r\n");
  const removedId = '"i\\u0064": "a"';
  expect(added.sourceText).not.toContain(removedId);
  const removedNodeOnly = prepared(prepareBlueprintEdits(
    JSON.stringify({ ...afterRemove, extensions: { keep: "untouched" } }, null, 2).replaceAll("\n", "\r\n"),
    [{ kind: "remove-node", nodeId: "b", edgeIds: [] }], registry));
  expect(removedNodeOnly.sourceText).toContain('"extensions": {\r\n    "keep": "untouched"\r\n  }');
  expect(JSON.parse(removedNodeOnly.sourceText).nodes).toEqual([]);
});

it("refuses editing UnknownNode targets and guards channel and driver references", () => {
  const { registry, bundle } = exampleRegistry();
  const unknownDocument: any = emptyDocument(bundle);
  unknownDocument.nodes = [{
    id: "mystery", unitId: "main", typeId: "org.unknown/node", nodeDefinitionVersion: "1.0.0",
    properties: { secret: "keep" }, ports: [{ id: "out", name: "Out", direction: "out", kind: "data", typeId: "org.unknown/type@1" }],
  }];
  unknownDocument.edges = [{ id: "edge", kind: "data", source: { nodeId: "mystery", portId: "out" }, target: { nodeId: "mystery", portId: "out" } }];
  const unknownText = JSON.stringify(unknownDocument);
  failed(prepareBlueprintEdits(unknownText, [{ kind: "remove-node", nodeId: "mystery", edgeIds: ["edge"] }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(unknownText, [{ kind: "add-edge", edgeId: "new", from: { nodeId: "mystery", portId: "out" }, to: { nodeId: "mystery", portId: "out" } }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(unknownText, [{ kind: "remove-edge", edgeId: "edge" }], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(unknownText, [{ kind: "node-property", sourceIndex: 0, property: "secret", value: "x" }], registry), "TARGET_UNAVAILABLE");

  const { registry: emptyRegistry, bundle: bundle2 } = exampleRegistry();
  const base = prepared(prepareBlueprintEdits(JSON.stringify(emptyDocument(bundle2)), [
    { kind: "add-node", nodeId: "a", typeId: "org.blueprint.qt/start", unitId: "main" },
  ], emptyRegistry)).sourceText;
  const withChannel = JSON.parse(base);
  withChannel.channels = [{
    id: "channel", source: { unitId: "main", nodeId: "a", portId: "flow-out" },
    target: { unitId: "main", nodeId: "a", portId: "flow-out" },
    wireSchema: { typeId: "org.blueprint.qt/QString@1", schema: true },
    bridge: { pluginId: "org.blueprint.qt", version: "1.0.0", configuration: {} },
  }];
  failed(prepareBlueprintEdits(JSON.stringify(withChannel), [{ kind: "remove-node", nodeId: "a", edgeIds: [] }], registry), "TARGET_UNAVAILABLE");
  const withDriver = JSON.parse(base);
  withDriver.driverBindings = [{ id: "driver", unitId: "main", mode: "Snapshot", interfaceContract: {}, files: [] }];
  failed(prepareBlueprintEdits(JSON.stringify(withDriver), [{ kind: "remove-node", nodeId: "a", edgeIds: [] }], registry), "TARGET_UNAVAILABLE");
});

it("replays mixed edits in order, updates sourceIndex by step, and rolls back failed batches", () => {
  const { registry, bundle } = exampleRegistry();
  const source = JSON.stringify(emptyDocument(bundle));
  const built = prepared(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "gone", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "keep", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
    { kind: "node-property", sourceIndex: 1, property: "description", value: "before removal" },
    { kind: "remove-node", nodeId: "gone", edgeIds: [] },
    // sourceIndex 0 now refers to "keep" after removal.
    { kind: "node-property", sourceIndex: 0, property: "description", value: "after removal" },
  ], registry));
  expect(JSON.parse(built.sourceText).nodes[0].properties.description).toBe("after removal");

  failed(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "ok", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-edge", edgeId: "bad", from: { nodeId: "ok", portId: "flow-out" }, to: { nodeId: "ok", portId: "flow-in" } },
  ], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(source, [
    { kind: "project-name", value: "changed" },
    { kind: "project-name", value: "again" },
    { kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/start", unitId: "main" },
  ], registry), "OVERLAPPING_EDITS");
  failed(prepareBlueprintEdits(source, [
    { kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "node-property", sourceIndex: 0, property: "name", value: 17 },
  ], registry), "PROPERTY_CONTRACT");
});

it("keeps minimum-cardinality deficits editable with diagnostics retained while compile stays strict", async () => {
  const { handleCompileRequest } = await import("./blueprint-compile.js");
  const { createHash } = await import("node:crypto");
  const bundle = exampleBundle();
  const page = bundle.descriptors[0].nodeDefinitions.find((definition: any) => definition.typeId === "org.blueprint.qt/ui-page");
  const flowIn = page.ports.find((port: any) => port.id === "flow-in");
  flowIn.minConnections = 2;
  flowIn.maxConnections = 2;
  const registry = new PluginRegistry();
  expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
  const sourceText = JSON.stringify(emptyDocument(bundle));
  const compile = (text: string) => handleCompileRequest({
    protocolVersion: 2, requestId: "min-card", operation: "compile", sourceText: text,
    expectedSha256: createHash("sha256").update(text, "utf8").digest("hex"),
    registry: bundle,
  });
  const nodes = prepared(prepareBlueprintEdits(sourceText, [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
    { kind: "add-node", nodeId: "page", typeId: "org.blueprint.qt/ui-page", unitId: "main" },
    { kind: "add-node", nodeId: "end", typeId: "org.blueprint.qt/end", unitId: "main" },
  ], registry));
  expect(nodes.readResult.semanticValid).toBe(false);
  expect(nodes.diagnostics).toContainEqual(expect.objectContaining({ code: "PORT_CARDINALITY", nodeId: "page", portId: "flow-in" }));
  expect(compile(nodes.sourceText)).toMatchObject({ canGenerate: false, result: { status: "failed" } });
  const partial = prepared(prepareBlueprintEdits(nodes.sourceText, [
    { kind: "add-edge", edgeId: "first", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "logic", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "second", from: { nodeId: "logic", portId: "flow-out" }, to: { nodeId: "page", portId: "flow-in" } },
    { kind: "add-edge", edgeId: "last", from: { nodeId: "page", portId: "flow-out" }, to: { nodeId: "end", portId: "flow-in" } },
  ], registry));
  // One of two required incoming connections exists: still editable, diagnostic retained, compile fails.
  expect(partial.diagnostics).toContainEqual(expect.objectContaining({ code: "PORT_CARDINALITY", nodeId: "page", portId: "flow-in" }));
  expect(compile(partial.sourceText).canGenerate).toBe(false);
  // Removing a node leaves an incomplete graph editable with retained diagnostics.
  const removed = prepared(prepareBlueprintEdits(partial.sourceText, [
    { kind: "remove-node", nodeId: "end", edgeIds: ["last"] },
  ], registry));
  expect(removed.readResult.semanticValid).toBe(false);
  expect(compile(removed.sourceText).canGenerate).toBe(false);
});

it("validates wire topology edits through preview and save envelopes", async () => {
  const { handleBlueprintDocumentRequest } = await import("./blueprint-document-protocol.js");
  const bundle = exampleBundle();
  const sourceText = JSON.stringify(emptyDocument(bundle));
  const base = { protocolVersion: 2, requestId: "topology", registry: bundle };
  const reply = await handleBlueprintDocumentRequest({
    ...base, operation: "preview", sourceText,
    edits: [
      { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
      { kind: "add-node", nodeId: "end", typeId: "org.blueprint.qt/end", unitId: "main" },
      { kind: "add-edge", edgeId: "flow", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "end", portId: "flow-in" } },
    ],
  });
  expect(reply.result).toMatchObject({ status: "prepared", canGenerate: false });
  if (reply.result.status !== "prepared") throw new Error("expected prepared reply");
  expect(JSON.parse(reply.result.sourceText).edges).toEqual([{
    id: "flow", kind: "control",
    source: { nodeId: "start", portId: "flow-out" }, target: { nodeId: "end", portId: "flow-in" },
  }]);
  const malformed = await handleBlueprintDocumentRequest({
    ...base, operation: "preview", sourceText,
    edits: [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main", properties: [] }],
  });
  expect(malformed.result).toMatchObject({ status: "failed", code: "INVALID_EDIT", writeState: "not-written" });
});

it("runs span helpers deterministically for append and compact removal", () => {
  const text = '[\r\n  {"id":"a"},\r\n  {"id":"b"},\r\n  {"id":"c"}\r\n]';
  const index = indexJsonValueSpans(text);
  expect(applyTextRanges(text, [appendArrayItemRange(text, index, '{"id":"d"}')])).toBe(
    '[\r\n  {"id":"a"},\r\n  {"id":"b"},\r\n  {"id":"c"},\r\n  {"id":"d"}\r\n]');
  expect(applyTextRanges(text, arrayRemovalRanges(index, [0, 1]))).toBe('[\r\n  {"id":"c"}\r\n]');
  expect(applyTextRanges(text, arrayRemovalRanges(index, [1]))).toBe('[\r\n  {"id":"a"},\r\n  {"id":"c"}\r\n]');
  expect(applyTextRanges(text, arrayRemovalRanges(index, [0, 1, 2]))).toBe("[]");
});

function chainForRemoval(count: number) {
  const { registry, bundle } = exampleRegistry();
  const def = registry.getNode("org.blueprint.qt/logic-module", "1.0.0-draft.1")!.declaration;
  const nodes = Array.from({ length: count }, (_, i) => ({
    id: "n" + i, unitId: "main", typeId: def.typeId, nodeDefinitionVersion: def.nodeDefinitionVersion,
    properties: { name: "n" + i, description: "Untouched  空格  " + i }, ports: declaredStaticPorts(def),
  }));
  const edges = nodes.slice(1).map((node, i) => ({ id: "e" + i, kind: "control",
    source: { nodeId: nodes[i].id, portId: "flow-out" },
    target: { nodeId: node.id, portId: "flow-in" },
  }));
  const source = JSON.stringify({ ...emptyDocument(bundle), nodes, edges }, null, 2).replace(/\n/g, "\r\n");
  return { registry, source };
}

it("validates a contiguous removal run as a batch with the same bytes as ordered single steps", () => {
  const { registry, source } = chainForRemoval(12);
  const removals: BlueprintEdit[] = [
    { kind: "remove-edge", edgeId: "e2" },
    { kind: "remove-node", nodeId: "n1", edgeIds: ["e0", "e1"] },
    { kind: "remove-node", nodeId: "n0", edgeIds: [] },
    { kind: "remove-node", nodeId: "n4", edgeIds: ["e4", "e3"] },
    { kind: "remove-node", nodeId: "n3", edgeIds: [] },
    { kind: "remove-node", nodeId: "n11", edgeIds: ["e10"] },
  ];
  const expected = removals.reduce((text, edit) =>
    prepared(prepareBlueprintEdits(text, [edit], registry)).sourceText, source);
  const validate = vi.spyOn(registry, "validate");
  const result = prepared(prepareBlueprintEdits(source, removals, registry));
  expect(result.sourceText).toBe(expected);
  expect(validate.mock.calls.length).toBeLessThanOrEqual(2);
  validate.mockRestore();
  const renamed = prepared(prepareBlueprintEdits(source, [...removals,
    { kind: "node-property", sourceIndex: 0, property: "name", value: "New title" },
    { kind: "remove-node", nodeId: "n10", edgeIds: ["e9"] },
  ], registry));
  expect(JSON.parse(renamed.sourceText).nodes[0]).toMatchObject({ id: "n2", properties: { name: "New title" } });
  failed(prepareBlueprintEdits(source, [...removals, removals[0]], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(source, [...removals, removals[1]], registry), "TARGET_UNAVAILABLE");
  failed(prepareBlueprintEdits(source, [...removals,
    { kind: "remove-node", nodeId: "n2", edgeIds: ["e2"] },
  ], registry), "TARGET_UNAVAILABLE");
});

it("supports one large, bounded selection without relaxing the ordered edit limit", () => {
  const { registry, source } = chainForRemoval(300);
  const items = Array.from({ length: 300 }, (_, i) => ({
    kind: "remove-node" as const, nodeId: "n" + i, edgeIds: i === 299 ? [] : ["e" + i],
  }));
  const remove = (items: unknown) => prepareBlueprintEdits(source, [
    { kind: "remove-selection", items } as BlueprintEdit,
  ], registry);
  failed(prepareBlueprintEdits(source, items, registry), "RESOURCE_LIMIT");
  const cleared = prepared(remove(items));
  expect(JSON.parse(cleared.sourceText)).toMatchObject({ nodes: [], edges: [] });
  expect(cleared.sourceText).toContain("\r\n");
  failed(remove([...items.slice(0, 299), { ...items[299], edgeIds: ["e298"] }]), "TARGET_UNAVAILABLE");
  failed(remove([...items, { kind: "add-node", nodeId: "a" }]), "INVALID_EDIT");
  failed(remove([{ kind: "remove-selection", items }]), "INVALID_EDIT");
  failed(remove([]), "INVALID_EDIT");
  failed(remove([null]), "INVALID_EDIT");
  failed(remove(Array(4097).fill(items[0])), "RESOURCE_LIMIT");
  failed(remove([{ ...items[0], edgeIds: Array(4097).fill("e0") }]), "RESOURCE_LIMIT");
});
