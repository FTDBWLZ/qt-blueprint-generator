import fs from "node:fs/promises";
import { readFileSync } from "node:fs";
import { createHash } from "node:crypto";
import os from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { PluginRegistry } from "./plugin-registry.js";
import { prepareBlueprintEdits, saveEditedBlueprintDocument, type BlueprintEdit } from "./blueprint-document-editor.js";
import { handleBlueprintDocumentRequest } from "./blueprint-document-protocol.js";
import { loadBlueprintDocument } from "./blueprint-document-store.js";

vi.setConfig({ testTimeout: 30_000 });
const bundle = (): any => JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/trust.json", import.meta.url), "utf8"));
const emptyDocument = (declarations: any) => JSON.stringify({
  schemaVersion: 2,
  projectId: "topology-save",
  projectName: "Topology Save",
  pluginLocks: declarations.trustedLocks.map((lock: any) => ({ ...lock })),
  units: [{ id: "main", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
  nodes: [],
  edges: [],
  channels: [],
  driverBindings: [],
  extensions: { "org.example.keep": { text: "保留", list: [1, null] } },
});
const hash = (text: string) => createHash("sha256").update(text, "utf8").digest("hex");
const roots: string[] = [];
async function directory(source: string) {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "blueprint-topology-"));
  roots.push(root);
  await fs.writeFile(path.join(root, "blueprint.json"), source);
  return root;
}
afterEach(async () => {
  vi.restoreAllMocks();
  for (const root of roots.splice(0)) await fs.rm(root, { recursive: true, force: true });
});
const registryFor = (declarations: any) => {
  const registry = new PluginRegistry();
  expect(registry.register(declarations.descriptors, declarations.trustedLocks).diagnostics).toEqual([]);
  return registry;
};

it("rechecks large selections against the on-disk baseline and preserves opaque data", async () => {
  const declarations = bundle();
  const seed = prepareBlueprintEdits(emptyDocument(declarations), [
    { kind: "add-node", nodeId: "seed", typeId: "org.blueprint.qt/logic-module", unitId: "main" },
  ], registryFor(declarations));
  if (seed.status !== "prepared") throw new Error(JSON.stringify(seed));
  const obj = JSON.parse(seed.sourceText), first = obj.nodes[0];
  obj.nodes = Array.from({ length: 300 }, (_, i) => ({ ...first, id: "n" + i }));
  const sourceText = JSON.stringify(obj), dir = await directory(sourceText);
  const items = obj.nodes.map(({ id }: {id: string}) => ({ kind: "remove-node", nodeId: id, edgeIds: [] }));
  const request = { protocolVersion: 2, requestId: "many", registry: declarations, operation: "save",
    directory: dir, expectedSha256: hash(sourceText), sourceText, edits: [{ kind: "remove-selection", items }] };
  const file = path.join(dir, "blueprint.json");
  await fs.writeFile(file, sourceText + " ");
  const stale = await handleBlueprintDocumentRequest(request);
  expect(stale.result).toMatchObject({ status: "failed", writeState: "not-written" });
  expect(await fs.readFile(file, "utf8")).toBe(sourceText + " ");
  await fs.writeFile(file, sourceText);
  const bad = await handleBlueprintDocumentRequest({ ...request, edits: [
    { kind: "remove-selection", items: [...items, items[0]] },
  ] });
  expect(bad.result).toMatchObject({ status: "failed", code: "TARGET_UNAVAILABLE", writeState: "not-written" });
  expect(await fs.readFile(file, "utf8")).toBe(sourceText);
  const result = await handleBlueprintDocumentRequest(request);
  expect(result.result).toMatchObject({ status: "saved", writeState: "verified" });
  expect(await fs.readFile(file, "utf8")).toBe(emptyDocument(declarations));
});

it("saves ordered topology edits, reloads them and preserves untouched source bytes", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  const preservedExtension = '"extensions":\r\n{\r\n    "org.example.keep": {"text":"保留","list":[1,null]}\r\n  }';
  const source = emptyDocument(declarations).replace(
    '"extensions":{"org.example.keep":{"text":"保留","list":[1,null]}}', preservedExtension);
  const dir = await directory(source);
  const edits: readonly BlueprintEdit[] = [
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-node", nodeId: "end", typeId: "org.blueprint.qt/end", unitId: "main" },
    { kind: "add-edge", edgeId: "flow", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "end", portId: "flow-in" } },
  ];
  const prepared = prepareBlueprintEdits(source, edits, registry);
  expect(prepared.status).toBe("prepared");
  if (prepared.status !== "prepared") throw new Error("expected prepared");
  const saved = await saveEditedBlueprintDocument({ directory: dir, sourceText: source, expectedSha256: hash(source), edits }, registry);
  expect(saved).toMatchObject({ status: "saved", writeState: "verified", sha256: hash(prepared.sourceText), canGenerate: false });
  if (saved.status !== "saved") throw new Error(JSON.stringify(saved));
  const disk = await fs.readFile(path.join(dir, "blueprint.json"), "utf8");
  expect(disk).toBe(prepared.sourceText);
  expect(disk).toContain(preservedExtension);
  expect(JSON.parse(disk).nodes.map((node: any) => node.id)).toEqual(["start", "end"]);
  expect(JSON.parse(disk).edges).toEqual([{
    id: "flow", kind: "control",
    source: { nodeId: "start", portId: "flow-out" }, target: { nodeId: "end", portId: "flow-in" },
  }]);
  const loaded = await loadBlueprintDocument(dir, registry);
  expect(loaded).toMatchObject({ status: "loaded", sha256: saved.sha256, readResult: { status: "read", semanticValid: true } });
  const second = await saveEditedBlueprintDocument({
    directory: dir, sourceText: prepared.sourceText, expectedSha256: hash(prepared.sourceText),
    edits: [{ kind: "remove-node", nodeId: "end", edgeIds: ["flow"] }, { kind: "remove-node", nodeId: "start", edgeIds: [] }],
  }, registry);
  expect(second).toMatchObject({ status: "saved", writeState: "verified" });
  expect(JSON.parse(await fs.readFile(path.join(dir, "blueprint.json"), "utf8")).nodes).toEqual([]);
});

it("rejects a failing topology batch atomically without disk writes", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  const source = emptyDocument(declarations), dir = await directory(source);
  const edits: readonly BlueprintEdit[] = [
    { kind: "project-name", value: "Should not persist" },
    { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main" },
    { kind: "add-edge", edgeId: "bad", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "start", portId: "flow-in" } },
  ];
  const saved = await saveEditedBlueprintDocument({ directory: dir, sourceText: source, expectedSha256: hash(source), edits }, registry);
  expect(saved).toMatchObject({ status: "failed", writeState: "not-written", canGenerate: false });
  expect(saved).not.toHaveProperty("sourceText");
  expect(await fs.readFile(path.join(dir, "blueprint.json"), "utf8")).toBe(source);
  expect(await fs.readdir(dir)).toEqual(["blueprint.json"]);
});

it("deep-captures nested topology edit fields before the first await", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  const source = emptyDocument(declarations), dir = await directory(source);
  const properties = { name: "Original name", description: "Original description" };
  const from = { nodeId: "logic", portId: "message-out" };
  const to = { nodeId: "page", portId: "message-in" };
  const edgeIds = ["will-be-linked"];
  const edits: BlueprintEdit[] = [
    { kind: "add-node", nodeId: "logic", typeId: "org.blueprint.qt/logic-module", unitId: "main", properties },
    { kind: "add-node", nodeId: "page", typeId: "org.blueprint.qt/ui-page", unitId: "main" },
    { kind: "add-edge", edgeId: "data", from, to },
  ];
  const saving = saveEditedBlueprintDocument({ directory: dir, sourceText: source, expectedSha256: hash(source), edits }, registry);
  properties.name = "Mutated"; properties.description = "Mutated";
  from.portId = "changed"; to.nodeId = "changed";
  edgeIds.push("mutated");
  edits.push({ kind: "remove-node", nodeId: "logic", edgeIds: ["data"] });
  const saved = await saving;
  expect(saved).toMatchObject({ status: "saved" });
  const document = JSON.parse(await fs.readFile(path.join(dir, "blueprint.json"), "utf8"));
  expect(document.nodes.map((node: any) => node.id)).toEqual(["logic", "page"]);
  expect(document.nodes[0].properties.name).toBe("Original name");
  expect(document.edges).toEqual([{
    id: "data", kind: "data",
    source: { nodeId: "logic", portId: "message-out" }, target: { nodeId: "page", portId: "message-in" },
  }]);
});

it("saves topology through the version 2 save envelope and preserves explicit negative zero", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  // Add a declared numeric default and use a dedicated registry to exercise -0 serialization through wires.
  declarations.descriptors[0].nodeDefinitions[0].propertiesSchema.properties.amount = { type: "number", default: -0 };
  const explicitRegistry = registryFor(declarations);
  const source = emptyDocument(declarations), dir = await directory(source);
  const reply = await handleBlueprintDocumentRequest({
    protocolVersion: 2, requestId: "topology-save", operation: "save", directory: dir, registry: declarations,
    sourceText: source, expectedSha256: hash(source),
    edits: [
      { kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main", properties: { name: "Start", amount: -0 } },
      { kind: "add-node", nodeId: "end", typeId: "org.blueprint.qt/end", unitId: "main" },
      { kind: "add-edge", edgeId: "flow", from: { nodeId: "start", portId: "flow-out" }, to: { nodeId: "end", portId: "flow-in" } },
    ],
  });
  expect(reply).toMatchObject({ protocolVersion: 2, requestId: "topology-save", operation: "save", canGenerate: false });
  expect(reply.result).toMatchObject({ status: "saved", writeState: "verified" });
  if (reply.result.status !== "saved") throw new Error(JSON.stringify(reply.result));
  const disk = await fs.readFile(path.join(dir, "blueprint.json"), "utf8");
  expect(disk).toContain('"amount":-0');
  expect(reply.result.sha256).toBe(hash(disk));
  expect(await loadBlueprintDocument(dir, explicitRegistry)).toMatchObject({ status: "loaded", sha256: reply.result.sha256 });
  expect(registry).toBeDefined();
});

it("rejects malformed wire topology edits and preserves the baseline without writes", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  const source = emptyDocument(declarations), dir = await directory(source);
  const base = { protocolVersion: 2, requestId: "bad-wire", operation: "save", directory: dir, registry: declarations,
    sourceText: source, expectedSha256: hash(source) };
  for (const edit of [
    { kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/start" },
    { kind: "remove-node", nodeId: "n", edgeIds: ["e", "e"] },
    { kind: "add-edge", edgeId: "e", from: { nodeId: "n", portId: "p" } },
    { kind: "remove-edge", edgeId: "" },
    { kind: "add-node", nodeId: "n", typeId: "org.blueprint.qt/start", unitId: "main", properties: [] },
  ]) {
    const reply = await handleBlueprintDocumentRequest({ ...base, edits: [edit] });
    expect(reply).toMatchObject({ operation: "save", canGenerate: false, result: { status: "failed", code: "INVALID_EDIT", writeState: "not-written" } });
    expect(reply.result).not.toHaveProperty("sourceText");
  }
  expect(await fs.readFile(path.join(dir, "blueprint.json"), "utf8")).toBe(source);
  expect(registry).toBeDefined();
});

it("enforces resource limits on nested topology properties before any write", async () => {
  const declarations = bundle(), registry = registryFor(declarations);
  const source = emptyDocument(declarations), dir = await directory(source);
  let deep: any = {};
  const root = deep;
  for (let index = 0; index < 17_000; index++) { deep.next = {}; deep = deep.next; }
  const saved = await saveEditedBlueprintDocument({
    directory: dir, sourceText: source, expectedSha256: hash(source),
    edits: [{ kind: "add-node", nodeId: "start", typeId: "org.blueprint.qt/start", unitId: "main", properties: root }],
  }, registry);
  expect(saved).toMatchObject({ status: "failed", code: "RESOURCE_LIMIT", writeState: "not-written" });
  expect(await fs.readFile(path.join(dir, "blueprint.json"), "utf8")).toBe(source);
});
