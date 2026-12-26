import { spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import { afterAll, beforeAll, expect, it } from "vitest";
const cwd = fileURLToPath(new URL(".", import.meta.url));
const temporary = mkdtempSync(resolve(tmpdir(), "读取-reader-"));
const runtime = resolve(temporary, "部署");
const entry = resolve(runtime, "tools/schema-contracts/blueprint-reader-cli.js");
beforeAll(() => {
  const result = spawnSync(process.execPath, [resolve(cwd, "build-reader.mjs"), runtime], { encoding: "utf8" });
  expect(result.status, result.stderr + result.stdout).toBe(0);
}, 30000);
afterAll(() => rmSync(temporary, { recursive: true, force: true }));

// Stage a synthetic checkout so private-file sentinels and links never touch
// the developer's schemas or installed dependencies.
function stageAssets(source: string, output: string) {
  return spawnSync(process.execPath, [
    "--input-type=module", "-e",
    'import { stageReaderAssets } from "./build-reader.mjs"; stageReaderAssets(process.argv[1], process.argv[2]);',
    source, output,
  ], { cwd, encoding: "utf8" });
}

it("deploys only the two schemas, compiled scripts and listed runtime dependencies", () => {
  const source = resolve(temporary, "source");
  const deployment = resolve(temporary, "staged");
  const manifest: string[] = JSON.parse(readFileSync(resolve(cwd, "reader-runtime-files.json"), "utf8"));
  const moduleFiles = manifest.map(file => "tools/schema-contracts/node_modules/" + file);
  const privateFiles = [
    "schemas/.env", "schemas/credentials.json", "schemas/nested/local.key",
    "tools/schema-contracts/node_modules/ajv/dist/local.js",
    "tools/schema-contracts/node_modules/ajv/dist/refs/private.json",
    "tools/schema-contracts/node_modules/ajv/dist/2020.js.map",
    "tools/schema-contracts/node_modules/fast-uri/test/private.ts",
    "tools/schema-contracts/node_modules/fast-uri/.npmrc",
  ];
  const schemas = ["schemas/blueprint-v2.schema.json", "schemas/plugin-descriptor-v1.schema.json"];
  for (const file of [...schemas, ...moduleFiles, ...privateFiles]) {
    const path = resolve(source, file);
    mkdirSync(dirname(path), { recursive: true });
    writeFileSync(path, privateFiles.includes(file) ? "DO-NOT-SHIP" : "runtime");
  }
  const staged = stageAssets(source, deployment);
  expect(staged.status, staged.stderr).toBe(0);
  for (const file of privateFiles)
    expect(existsSync(resolve(deployment, file.replace("tools/schema-contracts/", ""))), file).toBe(false);

  const expected = ["package.json", ...schemas, ...manifest.map(file => "node_modules/" + file)].sort();
  for (const root of [runtime, deployment]) {
    const files = readdirSync(root, { recursive: true, withFileTypes: true })
      .filter(file => file.isFile())
      .map(file => relative(root, resolve(file.parentPath, file.name)).split(sep).join("/"));
    expect(files.filter(file => !/^tools\/schema-contracts\/[\w-]+\.js$/.test(file)).sort()).toEqual(expected);
  }
});

it("rejects a linked schema directory even when it contains approved names", () => {
  const source = resolve(temporary, "linked-source");
  mkdirSync(source);
  symlinkSync(resolve(runtime, "schemas"), resolve(source, "schemas"), process.platform === "win32" ? "junction" : "dir");
  const staged = stageAssets(source, resolve(temporary, "linked-deployment"));
  expect(staged.status).not.toBe(0);
  expect(staged.stderr).toContain("symbolic link");
});

const request = () => ({ protocolVersion: 1, requestId: "温度-1", sourceText: readFileSync(resolve(cwd, "../../tests/fixtures/plugin-descriptors/blueprint.json"), "utf8"), registry: { descriptors: [], trustedLocks: [] } });
function invoke(input: string | Buffer) {
  return spawnSync(process.execPath, [entry], { input, encoding: "utf8", maxBuffer: 40 * 1024 * 1024, timeout: 15000, cwd: temporary });
}
it("runs compiled and relocated without source TS, reads Unicode and waits for stdin EOF", async () => {
  const child = spawn(process.execPath, [entry], { cwd: temporary });
  const exit = new Promise(resolve => child.on("close", resolve));
  let output = ""; child.stdout.on("data", data => { output += data; });
  child.stdin.write(JSON.stringify(request()));
  await new Promise(resolve => setTimeout(resolve, 100));
  expect(output).toBe("");
  child.stdin.end(); await exit;
  expect(output).not.toBe("");
  expect(JSON.parse(output)).toMatchObject({ status: "read", requestId: "温度-1", canGenerate: false });
});
it.each(["{", "{}{}", "", Buffer.from([0xff, 0xc0, 0x80])])("returns exactly one bounded error for malformed bytes or multiple requests", input => {
  const result = invoke(input); expect(result.status, result.stderr).toBe(0);
  expect(JSON.parse(result.stdout)).toMatchObject({ status: "error", canGenerate: false });
});
it("rejects oversize stdin and source before parsing a blueprint", () => {
  const input = invoke(" ".repeat(32 * 1024 * 1024 + 1));
  expect(JSON.parse(input.stdout)).toMatchObject({ status: "error", diagnostics: [{ code: "REQUEST_TOO_LARGE" }] });
  const source = invoke(JSON.stringify({ ...request(), sourceText: "x".repeat(8 * 1024 * 1024 + 1) }));
  expect(JSON.parse(source.stdout)).toMatchObject({ status: "error", diagnostics: [{ code: "SOURCE_TOO_LARGE" }] });
}, 20000);
it("keeps request correlation when diagnostics make the reply exceed its output limit", () => {
  const value = request();
  const document = JSON.parse(value.sourceText);
  document.nodes[0].ports = Array.from({ length: 60000 }, () => ({ ...document.nodes[0].ports[0] }));
  const result = invoke(JSON.stringify({ ...value, sourceText: JSON.stringify(document) }));
  expect(result.status, result.stderr).toBe(0);
  expect(JSON.parse(result.stdout)).toMatchObject({ requestId: "温度-1", status: "error", diagnostics: [{ code: "REPLY_TOO_LARGE" }] });
}, 20000);
function example() {
  const directory = resolve(cwd, "../../examples/blueprint-v2-readonly");
  const registry = JSON.parse(readFileSync(resolve(directory, "trusted-declarations.json"), "utf8"));
  const document = JSON.parse(readFileSync(resolve(directory, "blueprint.json"), "utf8"));
  return { document, base: { protocolVersion: 2, requestId: "example-1", registry } };
}
it("keeps matching snapshots for small legacy requests and honors explicit compact replies", () => {
  const { document, base } = example();
  const sourceText = JSON.stringify(document);
  const preview = { ...base, operation: "preview", sourceText, edits: [{ kind: "project-name", value: "small" }] };
  const legacy = JSON.parse(invoke(JSON.stringify(preview)).stdout);
  expect(legacy.result.status).toBe("prepared");
  expect(legacy.result.readResult).toEqual(legacy.readResult);
  expect(legacy.result).not.toHaveProperty("readResultRef");
  const compact = JSON.parse(invoke(JSON.stringify({ ...preview, readResultRef: "/readResult" })).stdout);
  expect(compact.result.readResultRef).toBe("/readResult");
  expect(compact.result).not.toHaveProperty("readResult");
  expect(compact.readResult).toEqual(legacy.readResult);
}, 15000);
it("loads a 6 MiB editable label with a single snapshot and keeps the 32 MiB reply limit", () => {
  const { document, base } = example();
  const directory = mkdtempSync(resolve(temporary, "large-"));
  const file = resolve(directory, "blueprint.json");
  const load = (label: string) => {
    document.nodes[0].properties.label = label;
    const sourceText = JSON.stringify(document);
    expect(Buffer.byteLength(sourceText)).toBeLessThan(8 * 1024 * 1024);
    writeFileSync(file, sourceText);
    const run = invoke(JSON.stringify({ ...base, operation: "load", directory }));
    expect(run.status, run.stderr).toBe(0);
    expect(Buffer.byteLength(run.stdout)).toBeLessThanOrEqual(32 * 1024 * 1024);
    return JSON.parse(run.stdout);
  };
  const label = "x".repeat(6 * 1024 * 1024);
  const reply = load(label);
  expect(reply.result).toMatchObject({ status: "loaded", readResultRef: "/readResult" });
  expect("readResult" in reply.result).toBe(false);
  expect(reply.writable).toBe(true);
  expect(reply.readResult.document.nodes[0].properties.label === label).toBe(true);
  expect(reply.editTargets.nodes[0].properties[0].valueLiteral === JSON.stringify(label)).toBe(true);
  // Escaping the source and editable literal can still exceed the independent reply cap.
  expect(load("\\".repeat(3 * 1024 * 1024))).toMatchObject({
    requestId: base.requestId, operation: "load", canGenerate: false,
    result: { status: "failed", code: "REPLY_TOO_LARGE", writeState: "not-written" },
  });
}, 40000);
it("returns a single correlated failure for deep snapshots, including a committed Save As", () => {
  const { document, base } = example();
  const directory = mkdtempSync(resolve(temporary, "deep-"));
  const file = resolve(directory, "blueprint.json");
  const sourceText = JSON.stringify(document).slice(0, -1) + ',"extensions":{"deep":' +
    "[".repeat(10000) + '{"value":"original"}' + "]".repeat(10000) + "}}";
  const send = (input: object) => {
    const run = invoke(JSON.stringify(input));
    expect(run.status, run.stderr).toBe(0);
    expect(run.stdout.trim().split("\n")).toHaveLength(1);
    return JSON.parse(run.stdout);
  };
  for (const operation of ["save-as", "load"]) {
    const reply = send({ ...base, operation, directory, ...(operation === "save-as" ? { sourceText } : {}) });
    expect(reply).toMatchObject({
      protocolVersion: 2, requestId: base.requestId, operation, canGenerate: false,
      result: {
        status: "failed", code: "REPLY_SERIALIZATION_FAILED", message: expect.any(String), canGenerate: false,
        writeState: operation === "save-as" ? "committed-unverified" : "not-written",
      },
    });
    expect(readFileSync(file, "utf8")).toBe(sourceText);
  }
  expect(send({ ...base, protocolVersion: 1, sourceText })).toMatchObject({
    protocolVersion: 1, requestId: base.requestId, status: "error", diagnostics: [{ code: "REPLY_SERIALIZATION_FAILED" }],
  });
}, 30000);
it("uses the compiled relocated v2 load/preview/save closure and retains exact untouched bytes",()=>{
 const directory=resolve(temporary,"standalone");mkdirSync(directory);const sourceText=request().sourceText;writeFileSync(resolve(directory,"blueprint.json"),sourceText);
 const base={protocolVersion:2,requestId:"v2-relocated",registry:{descriptors:[],trustedLocks:[]},readResultRef:"/readResult"};
 const send=(operation:string,payload:object)=>{const result=invoke(JSON.stringify({...base,operation,...payload}));expect(result.status,result.stderr).toBe(0);return JSON.parse(result.stdout);};
 const loaded=send("load",{directory});expect(loaded).toMatchObject({protocolVersion:2,operation:"load",writable:true,result:{status:"loaded"}});
 const edits=[{kind:"project-name",value:"relocated edit"}];const preview=send("preview",{sourceText,edits});expect(preview.result.status).toBe("prepared");expect(readFileSync(resolve(directory,"blueprint.json"),"utf8")).toBe(sourceText);
 const saved=send("save",{directory,sourceText,expectedSha256:loaded.result.sha256,edits});expect(saved.result).toMatchObject({status:"saved",writeState:"verified"});expect(readFileSync(resolve(directory,"blueprint.json"),"utf8")).toBe(sourceText.replace('"Reading pipeline"','"relocated edit"'));
 expect(send("load",{directory}).result.sha256).toBe(saved.result.sha256);
 for (const reply of [loaded, preview, saved]) {
   expect(reply.result.readResultRef).toBe("/readResult");
   expect("readResult" in reply.result).toBe(false);
   expect(reply.readResult.status).toBe("read");
 }
},30000);
it("routes compiled catalog/create/save-as lifecycle operations with echoed operations",()=>{
 const registry=JSON.parse(readFileSync(resolve(cwd,"../../tests/fixtures/p2b-qt-generation/trust.json"),"utf8"));
 const sourceText=readFileSync(resolve(cwd,"../../tests/fixtures/p2b-qt-generation/blueprint.json"),"utf8");
 const base={protocolVersion:2,requestId:"p2d-cli",registry,readResultRef:"/readResult"};
 const send=(operation:string,payload:object)=>{const result=invoke(JSON.stringify({...base,operation,...payload}));expect(result.status,result.stderr).toBe(0);return JSON.parse(result.stdout);};
 const listed=send("catalog",{});expect(listed).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"catalog",canGenerate:false,result:{status:"catalog",targets:[{targetId:"org.blueprint.qt/widgets",pluginId:"org.blueprint.qt"}]}});expect(listed.result.nodes).toHaveLength(4);
 const created=resolve(temporary,"created-project");mkdirSync(created);
 const createReply=send("create",{directory:created,projectId:"cli-created",projectName:"CLI Created",targetId:"org.blueprint.qt/widgets"});
 expect(createReply).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"create",canGenerate:false,writable:true,result:{status:"loaded"},readResult:{status:"read",semanticValid:true},editTargets:{projectName:"CLI Created",nodes:[]}});
 expect(JSON.parse(readFileSync(resolve(created,"blueprint.json"),"utf8"))).toMatchObject({schemaVersion:2,projectId:"cli-created",projectName:"CLI Created",units:[{id:"main",targetId:"org.blueprint.qt/widgets",pluginId:"org.blueprint.qt"}],nodes:[],edges:[],channels:[],driverBindings:[]});
 const copied=resolve(temporary,"save-as-project");mkdirSync(copied);
 const saveReply=send("save-as",{directory:copied,sourceText});
 expect(saveReply).toMatchObject({protocolVersion:2,requestId:"p2d-cli",operation:"save-as",canGenerate:false,writable:true,result:{status:"loaded",sha256:expect.any(String)},readResult:{status:"read",sourceText}});
 expect(readFileSync(resolve(copied,"blueprint.json"),"utf8")).toBe(sourceText);
 const conflict=send("save-as",{directory:copied,sourceText});expect(conflict.result).toMatchObject({status:"failed",code:"CONFLICT",writeState:"not-written"});
 const rejected=send("save-as",{directory:copied,sourceText:"{"});
 expect(rejected).toMatchObject({readResult:{status:"rejected",sourceText:"{"},result:{status:"failed",writeState:"not-written"}});
 for (const reply of [createReply, saveReply, rejected]) {
   expect(reply.result.readResultRef).toBe("/readResult");
   expect("readResult" in reply.result).toBe(false);
 }
},30000);

it("suggests through the relocated CLI, keeps the supplied project untouched and refuses invalid edits", () => {
  const registry = JSON.parse(readFileSync(resolve(cwd, "../../examples/blueprint-v2-editor/trust.json"), "utf8"));
  const sourceText = JSON.stringify({
    schemaVersion: 2, projectId: "trial", projectName: "Trial", pluginLocks: registry.trustedLocks,
    units: [{ id: "main", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
    nodes: [], edges: [], channels: [], driverBindings: [],
  });
  const directory = mkdtempSync(resolve(temporary, "suggest-"));
  const path = resolve(directory, "blueprint.json");
  writeFileSync(path, sourceText);
  const base = { protocolVersion: 2, requestId: "suggest-1", registry, sourceText };
  const request = { ...base, operation: "suggest", mode: "draft", prompt: "做个按钮计数器", language: "zh_CN", directory };
  const plan = JSON.parse(invoke(JSON.stringify(request)).stdout);
  expect(plan).toMatchObject({
    requestId: "suggest-1", operation: "suggest", canGenerate: false,
    result: { status: "suggested", canGenerate: false },
  });
  expect(plan.result.edits).toHaveLength(9);
  const preview = JSON.parse(invoke(JSON.stringify({ ...base, operation: "preview", edits: plan.result.edits })).stdout);
  expect(preview.result.status).toBe("prepared");
  expect(preview.readResult.semanticValid).toBe(true);
  const failed = JSON.parse(invoke(JSON.stringify({ ...request, edits: [{ kind: "save" }] })).stdout);
  expect(failed).toMatchObject({
    requestId: "suggest-1", operation: "suggest", canGenerate: false,
    result: { status: "failed", writeState: "not-written", canGenerate: false },
  });
  expect(readFileSync(path, "utf8")).toBe(sourceText);
}, 30000);
