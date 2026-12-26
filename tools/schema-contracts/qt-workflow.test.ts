import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { expect, it } from "vitest";
import { handleBlueprintDocumentRequest } from "./blueprint-document-protocol.js";
import { handleCompileRequest } from "./blueprint-compile.js";
import { handleSuggestionRequest } from "./blueprint-suggestions.js";

const registry = JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/pipeline.json", import.meta.url), "utf8"));
const legacy = JSON.parse(readFileSync(new URL("../../examples/blueprint-v2-editor/trust.json", import.meta.url), "utf8"));
const base = { protocolVersion: 2, requestId: "workflow", registry };
const blank = (bundle = registry) => JSON.stringify({
  schemaVersion: 2, projectId: "sample", projectName: "Sample", pluginLocks: bundle.trustedLocks,
  units: [{ id: "main", pluginId: "org.blueprint.qt", targetId: "org.blueprint.qt/widgets", settings: {} }],
  nodes: [], edges: [], channels: [], driverBindings: [], extensions: { "org.example": { untouched: true } },
}, null, 2);
const invoke = async (prompt: string, sourceText = blank(), mode = "draft", extra = {}) =>
  (await handleSuggestionRequest({ ...base, operation: "suggest", sourceText, mode, language: "zh_CN", prompt, ...extra })).result;

async function apply(prompt: string, sourceText = blank(), mode = "draft", extra = {}) {
  const plan = await invoke(prompt, sourceText, mode, extra);
  if (plan.status !== "suggested") throw Error(JSON.stringify(plan));
  expect(plan.canGenerate).toBe(false);
  const prepared = (await handleBlueprintDocumentRequest({
    ...base, operation: "preview", sourceText, edits: plan.edits,
  })).result;
  if (prepared.status !== "prepared") throw Error(JSON.stringify(prepared));
  const printed = prepared.sourceText;
  const compiled = handleCompileRequest({
    ...base, operation: "compile", sourceText: printed, expectedSha256: createHash("sha256").update(printed).digest("hex"),
  }).result;
  if (compiled.status !== "compiled") throw Error(JSON.stringify(compiled));
  expect(JSON.parse(printed).extensions).toEqual({ "org.example": { untouched: true } });
  return { plan, printed, steps: compiled.targetIR.body.executionSteps };
}

it("ships versioned declarations without changing the old lock or reinterpreting an external bundle", async () => {
  const qt = registry.descriptors[0];
  expect(registry.trustedLocks[0].sha256).toBe(createHash("sha256").update(JSON.stringify(qt)).digest("hex"));
  expect(qt.nodeDefinitions.slice(0, 4)).toEqual(legacy.descriptors[0].nodeDefinitions);
  expect(registry.trustedLocks[0]).not.toEqual(legacy.trustedLocks[0]);
  expect(await invoke("做一个按钮计数器，每次点击加 1", blank(legacy), "draft", { registry: legacy })).toMatchObject({ status: "suggested" });
  expect(await invoke("加载文件列表，去重，排序，显示结果", blank(legacy), "draft", { registry: legacy }))
    .toMatchObject({ status: "failed", code: "PIPELINE_UNAVAILABLE" });
  expect(await invoke("读取文本，然后分词", blank(legacy))).toMatchObject({ status: "failed" });
});

it.each([
  ["串口调试助手，接收二进制帧，校验长度，显示结果", "QByteArray"],
  ["每隔 3 秒采集温度和湿度，过滤异常读数，显示曲线", "QVariantMap"],
  ["简易计算器，输入数值，计算含税金额，显示结果", "double"],
  ["文本编辑器，读取文本，查找并替换关键字，保存文件", "int"],
  ["TCP 客户端，接收字节流，解析报文，显示结果", "QByteArray"],
  ["图片浏览器，加载图片，缩放图片，显示预览", "QByteArray"],
  ["文件批量重命名工具，列出文件，过滤扩展名，批量重命名，预览结果", "QStringList"],
  ["读取植物样本列表，筛掉重复记录，按采集日期排序，在窗口展示", "QStringList"],
  ["Load a list of observatory names, deduplicate them, sort by latitude and show the ranking", "QStringList"],
  ["从称重传感器采集重量，换算为千克，做移动平均，显示读数", "double"],
  ["Read a binary stream, verify the header, extract frames and preview the result", "QByteArray"],
  ["读取所有条码记录并聚合为键值对，校验字段，显示结果", "QVariantMap"],
])("compiles action chains for %s", async (prompt, expected) => {
  const { steps, plan } = await apply(prompt);
  expect(steps.length).toBeGreaterThanOrEqual(3);
  expect(steps[0].inputs).toHaveLength(0);
  expect(steps.at(-1)?.kind).toBe("UiPage");
  expect(new Set(steps.map(s => s.nodeId)).size).toEqual(steps.length);
  for (const [i, step] of steps.entries()) {
    expect(step.name.trim()).toBeTruthy();
    expect(step.description.trim()).toBeTruthy();
    if (!i) continue;
    expect(step.inputBindings.map(b => b.qtType).sort()).toEqual(["QString", expected].sort());
    for (const binding of step.inputBindings) {
      expect(binding.sourceNodeId).toBe(steps[i - 1].nodeId);
      expect(steps[i - 1].outputs).toContainEqual(expect.objectContaining({
        qtType: binding.qtType, name: binding.name, portId: binding.sourcePortId,
      }));
    }
    const declaration = plan.edits.find(edit => edit.kind === "add-node" && edit.nodeId === step.nodeId);
    expect(declaration).toMatchObject({ typeId: step.sourceTypeId });
  }
});

it("does not accept a familiar typed ID with mismatched static ports from an external registry", async () => {
  const alternate = structuredClone(registry);
  for (const def of alternate.descriptors[0].nodeDefinitions)
    for (const port of def.ports)
      if (port.name === "items") port.typeId = "org.blueprint.qt/int@1";
  // All neighbours agree on the wrong type, so adjacency alone would pass.
  expect(await invoke("读入文件列表，排序，显示结果", blank(alternate), "draft", { registry: alternate }))
    .toMatchObject({ status: "failed" });
});

it("recognizes an unseen equivalent workflow without using an application name", async () => {
  const cn = await apply("读取星图文件列表，剔除重复项，按名称排序，显示列表");
  const en = await apply("Import a list of constellations then deduplicate and sort by name, display the results",
    blank(), "draft", { language: "en" });
  expect(cn.steps.map(step => step.sourceTypeId)).toEqual(en.steps.map(step => step.sourceTypeId));
  expect(cn.steps.map(step => step.description).join(" ")).toMatch(/星图.*重复.*排序/);
  expect(en.steps.map(step => step.description).join(" ")).toMatch(/constellations.*deduplicate.*sort/i);
  expect(cn.steps.filter(s => s.kind === "LogicModule")).toHaveLength(3);
});

it.each([
  ["做个应用", "NEEDS_DETAIL"], ["读取 CSV 或 Excel 文件，显示结果", "AMBIGUOUS_REQUEST"],
  ["Read from disk or a web service", "AMBIGUOUS_REQUEST"], ["做两个独立页面", "UNSUPPORTED_WORKFLOW"],
  ["Make two parallel branches and join them", "UNSUPPORTED_WORKFLOW"], ["添加控制流循环", "UNSUPPORTED_WORKFLOW"],
  ["读取文件，然后写入".repeat(120), "WORKFLOW_TOO_LONG"],
])("asks for clarification or names the limit (case %#)", async (prompt, code) => {
  const failure = await invoke(prompt);
  expect(failure).toMatchObject({ status: "failed", code, canGenerate: false, writeState: "not-written" });
  expect(failure).not.toHaveProperty("edits");
  expect(failure).not.toHaveProperty("sourceText");
});

it("appends a processing step before the page and amends a single responsibility on the next turn", { timeout: 20000 }, async () => {
  const first = await apply("读入名单列表，然后去重并展示结果");
  const manual = first.printed.replace(JSON.stringify(first.steps.at(-1)!.name), '"Handmade UI"');
  const next = await apply("再增加按姓氏排序功能", manual, "modify");
  expect(next.steps.slice(0, -2)).toEqual(first.steps.slice(0, -1));
  expect(next.steps.at(-1)?.name).toBe("Handmade UI");
  expect(next.steps.at(-2)?.description).toContain("按姓氏排序");
  const id = next.steps.at(-2)!.nodeId;
  const last = await apply("将节点 " + id + " 的职责改为 按日期降序排列", next.printed, "modify");
  expect(last.plan.edits).toHaveLength(1);
  expect(last.steps.at(-2)?.description).toContain("按日期降序排列");
  expect(last.steps.at(-1)?.name).toBe("Handmade UI");
  const page = await apply("Show a search box on the page", last.printed, "modify", { language: "en" });
  expect(page.plan.edits).toHaveLength(1);
  expect(page.steps.at(-1)?.description).toContain("search box");
  expect(page.steps.at(-1)?.name).toBe("Handmade UI");
});

it.each([
  ["串口调试助手", "QByteArray"], ["温湿度监控软件", "QVariantMap"], ["简易计算器", "double"],
  ["文本编辑器", "int"], ["TCP 客户端", "QByteArray"], ["图片浏览器", "QByteArray"],
  ["文件批量重命名工具", "QStringList"], ["库房压力和流量监测工具", "QVariantMap"],
])("keeps the subject of short requests like %s and proposes a complete chain", async (title, type) => {
  const { steps } = await apply(title);
  expect(steps.length).toBeGreaterThanOrEqual(3);
  expect(steps.some(step => step.description.includes(title))).toBe(true);
  expect(steps.at(-1)?.inputBindings.map(port => port.qtType)).toEqual(expect.arrayContaining(["QString", type]));
});

it.each([
  ["读入文件列表，检测重名，在列表里预览新旧名称，确认后再批量重命名", "预览新旧名称", "重命名"],
  ["读取草稿，预览内容，再将结果写入文件", "预览内容", "写入文件"],
  ["读取当日的订单，等待用户确认，发送结果", "确认", "发送结果"],
  ["Read a list of files, preview changes, rename files only after confirmation", "preview changes", "rename files"],
  ["Load the invoice, ask for approval, then send it by email", "approval", "send it"],
])("keeps actions after preview or approval on the interactive page (%#)", async (prompt, review, action) => {
  const { steps } = await apply(prompt);
  const page = steps.at(-1)!;
  expect(page.kind).toBe("UiPage");
  expect(page.description).toContain(review);
  expect(page.description).toContain(action);
  expect(page.description.indexOf(review)).toBeLessThan(page.description.indexOf(action));
  for (const step of steps.slice(0, -1)) expect(step.description).not.toContain(action);
});

it("does not apply an externally supplied startup edit to a request gated on approval", async () => {
  const plan = await invoke("加载订单，发送结果，显示状态");
  if (plan.status !== "suggested") throw Error(JSON.stringify(plan));
  expect(await invoke("加载订单，确认后发送结果", blank(), "draft", { edits: plan.edits }))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
  const ordered = await apply("读取数据，保存结果，显示状态");
  expect(ordered.steps[1].description).toContain("保存结果");
});

it("checks eligibility locally before a paid request, without returning executable edits", async () => {
  const check = (prompt: string, extra = {}) => invoke(prompt, blank(), "draft", { preflight: true, ...extra });
  expect(await check("Load work orders, validate the rows and show a table"))
    .toEqual({ status: "eligible", canGenerate: false, writeState: "not-written" });
  expect(await check("读取账号，再显示在两个独立窗口")).toMatchObject({ code: "UNSUPPORTED_WORKFLOW" });
  expect(await check("Read items, ask for approval, then send them")).toMatchObject({ code: "UNSUPPORTED_WORKFLOW" });
  expect(await check("Read files", { edits: [] })).toMatchObject({ code: "PROTOCOL_INVALID" });
  expect(await check("Read files", { preflight: "yes" })).toMatchObject({ code: "PROTOCOL_INVALID" });
});

it("revalidates local edits that preserve the deferred page without permitting a new startup task", async () => {
  const prompt = "列出文件，预览，确认后再发送结果";
  const { plan } = await apply(prompt);
  const edits = [...plan.edits].map((e, i) => e.kind === "add-edge" ? { ...e, edgeId: "new-" + i } : e);
  expect(await invoke(prompt, blank(), "draft", { edits })).toMatchObject({ status: "suggested" });
  expect(await invoke(prompt, blank(), "draft", {
    edits: edits.map(e => e.kind === "add-node" && e.nodeId === "input"
      ? { ...e, properties: { name: "Send", description: "Send immediately" } } : e),
  })).toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
});

it.each([
  "用输入框接收两个小数，计算差值，再显示结果",
  "输入两个数值，求和，显示结果",
  "输入两个数，相乘，然后显示",
  "输入两个样本，显示差异",
  "Record two numeric values, calculate their product and show the answer",
  "读取进出流量，计算差值，记录结果",
])("keeps multiple numeric inputs together rather than forwarding one scalar (%#)", async prompt => {
  const { steps } = await apply(prompt);
  expect(steps[1].inputBindings.map(p => p.qtType)).toContain("QVariantMap");
});

it.each([
  ["读取报表，确认，再发送", "发送"],
  ["清单去重，再确认处理，点击“通过”发出通知", "发出通知"],
  ["批量发送任务，读取名单，预览名单，点击确认才发送", "发送"],
  ["自动发送邀请函，读取名单，检查重名，预览结果，确认后发送", "发送"],
  ["读取清单，先预览再重命名", "重命名"],
  ["重命名清单：读取文件夹，预览，确认后执行", "重命名"],
  ["Rename tool: open a list, preview, confirm and rename", "Rename tool"],
  ["读取列表，确认无误后批量重命名", "重命名"],
  ["先预览确认了再归档", "归档"],
  ["读取表单，等我点头再发送", "发送"],
  ["做一个按钮计数器，每点一次加一，确认后发送给同事", "发送给同事"],
  ["Tap a button to increment a counter, ask for approval and email the result", "email the result"],
  ["Read rows, let me review, then transfer the results", "transfer"],
])("preserves confirmation in a compound request including headings and unrecognized actions (%#)", async (prompt, action) => {
  const { steps } = await apply(prompt);
  expect(steps.at(-1)?.description).toContain("用户确认后");
  expect(steps.at(-1)?.description).toContain(action);
  for (const step of steps.slice(0, -1)) expect(step.description).not.toContain(action);
  expect(await invoke(prompt, blank(), "draft", { preflight: true }))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
});

it.each([
  ["读取文件列表，用 double 输出端口传递总价，显示金额", "double"],
  ["Collect a list of tests, use an int output port for the total, display the count", "int"],
  ["读取 JSON，输入类型为 QStringList，逐条展示", "QStringList"],
])("respects the explicitly requested payload type before inferring from nouns (%#)", async (prompt, type) => {
  const { steps } = await apply(prompt);
  expect(steps.at(-1)?.inputBindings.map(port => port.qtType)).toContain(type);
});

it("preflights explicit types against actual ports and validates a returned draft's final bindings", async () => {
  const prompt = "读取记录，使用 double 输出端口，显示数值";
  const check = (bundle: typeof registry) => invoke(prompt, blank(bundle), "draft", { registry: bundle, preflight: true });
  expect(await check(legacy)).toMatchObject({ status: "failed", code: "PIPELINE_UNAVAILABLE" });
  expect(await check(registry)).toMatchObject({ status: "eligible" });
  const other = await apply("获取文件列表，显示选择的条目");
  expect(await invoke(prompt, blank(), "draft", { edits: other.plan.edits }))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
  for (const unknown of ["输入端口使用 float", "Set the output type to uint32_t", "使用两个 double 输入端口", "Use two double output ports"]) {
    expect(await invoke(unknown, blank(), "draft", { preflight: true })).toMatchObject({ code: "UNSUPPORTED_WORKFLOW" });
  }
});

it("allows confirmation on a single page across turns without allowing an unsafe startup change", async () => {
  const basis = await apply("读入文件列表，去重，显示清单");
  const followup = "将节点 page 的职责改为预览差异，确认后写入文件";
  const next = await apply(followup, basis.printed, "modify");
  expect(next.steps.slice(0, -1)).toEqual(basis.steps.slice(0, -1));
  expect(next.steps.at(-1)?.description).toContain("确认后写入文件");
  expect(await invoke(followup, basis.printed, "modify", { edits: next.plan.edits })).toMatchObject({ status: "suggested" });
  expect(await invoke(followup.replace("page", "input"), basis.printed, "modify"))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
  expect(await invoke(followup, basis.printed, "modify", { edits: [
    ...next.plan.edits, { kind: "node-property", sourceIndex: 1, property: "description", valueLiteral: '"Write immediately"' },
  ] })).toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
});

it("keeps a button load operation distinct from counter increments", async () => {
  const draft = await apply("点击按钮加载图片，然后缩放到320像素并显示缩略图");
  expect(draft.steps.map(s => s.description).join(" ")).toMatch(/加载图片.*320像素.*缩略图/);
  expect(draft.steps[0].outputs.map(port => port.qtType)).toContain("QByteArray");
});

it.each([
  ["Collect pressure and weight, compute a 7-day average and show a trend line", "QVariantMap"],
  ["Read a number, subtract five and display the difference", "double"],
  ["Read two numbers, subtract the second from the first and display the difference", "QVariantMap"],
  ["Scan a folder of field notes, deduplicate entries and show the results", "QStringList"],
  ["采集风向和能见度，按小时汇总，显示趋势", "QVariantMap"],
  ["Sample conductivity and salinity, filter noise and display the reading", "QVariantMap"],
])("infers the payload from the input, not a word in its name (%#)", async (prompt, expected) => {
  const draft = await apply(prompt);
  expect(draft.steps.at(-1)?.inputBindings.map(port => port.qtType)).toContain(expected);
});

it("keeps a task embedded in a heading and attaches precision to the operation it qualifies", async () => {
  const first = await apply("做一个能把名单按地区分组的工具，标记空字段，显示汇总");
  expect(first.steps.map(s => s.name).join(" ")).toMatch(/汇总统计.*编辑内容/);
  const second = await apply("输入一个数值，换算为毫米，保留 3 位小数，显示结果");
  expect(second.steps).toHaveLength(3);
  expect(second.steps[1].description).toMatch(/换算.*3 位小数/);
});

it("distinguishes coordinated inputs from an enumeration of actions", async () => {
  const first = await apply("采集亮度、色调、饱和度，显示结果");
  expect(first.steps).toHaveLength(2);
  expect(first.steps[1].inputBindings.map(p => p.qtType)).toContain("QVariantMap");
  const second = await apply("读取名单、去重、排序、展示结果");
  expect(second.steps).toHaveLength(4);
  expect(second.steps.map(s => s.name).join(" ")).toMatch(/读入数据.*去除重复项.*排序/);
});

it.each([
  ["录入每个读者的卡号，去掉空项，按到馆时间排序，展示清单", "QStringList"],
  ["Read sample IDs in TSV, normalize the codes, detect duplicates and show results", "QStringList"],
  ["读入每件包裹的信息，去重，按日期排序，显示未送达的记录", "QStringList"],
  ["显示所有退款记录，按地区分组合计金额，再按金额排序", "QVariantMap"],
])("respects collection and group operations (%#)", async (prompt, type) => {
  const { steps } = await apply(prompt);
  expect(steps.at(-1)?.inputBindings.map(p => p.qtType)).toContain(type);
});

it("distinguishes stored settings from a connection and keeps the field list intact", async () => {
  const { steps } = await apply("让颜色、行距和字体可以编辑，记住本次设置");
  expect(steps.at(-2)?.name).toContain("保存");
  expect(steps.map(s => s.name).join(" ")).not.toMatch(/连接|配置/);
  expect(steps.some(s => s.description.includes("颜色、行距和字体"))).toBe(true);
  expect(steps.at(-1)?.inputBindings.map(p => p.qtType)).toContain("QVariantMap");
});

it("extracts aggregation requested as part of a chart for several dimensions", async () => {
  const { steps } = await apply("测量三个轴的加速度，显示实时曲线和每秒最小值");
  expect(steps[0].outputs.map(p => p.qtType)).toContain("QVariantMap");
  expect(steps.at(-2)?.name).toContain("统计");
  expect(steps.at(-2)?.description).toContain("每秒最小值");
  expect(steps.at(-1)?.description).toContain("曲线");
});

it("names the incompatible carrier instead of pretending binary input is numeric", async () => {
  expect(await invoke("读取二进制采样帧，统计校验失败的次数并显示百分比"))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW", message: expect.stringContaining("QByteArray") });
});

it("prefers the first action in a clause", async () => {
  const logs = await apply("Read a log file, filter timeouts and show results", blank(), "draft", { language: "en" });
  expect(logs.steps[0].name).toContain("Load");
  expect(logs.steps).toHaveLength(3);
});

it.each([
  ["把输入的米数换算成英尺", "输入", "换算"],
  ["从候选人名单里筛除没有联系方式的项，按姓氏排序", "名单", "筛除"],
])("separates an implied input from its operation (%#)", async (prompt, source, action) => {
  const draft = await apply(prompt);
  expect(draft.steps[0].description).toContain(source);
  expect(draft.steps[0].description).not.toContain(action);
  expect(draft.steps[1].description).toContain(action);
});

it("asks for input instead of swallowing unknown requests or inventing converters and parallel branches", async () => {
  for (const prompt of ["做一个好用的工具", "Foo, bar", "做点有趣的事情", "请把站点数据做得漂亮点", "Make this data look better"]) {
    expect(await invoke(prompt)).toMatchObject({ status: "failed", code: "NEEDS_DETAIL" });
  }
  for (const prompt of ["把 QByteArray 转为 QStringList", "用两个分支分别执行", "输入端口用 QImage"]) {
    expect(await invoke(prompt)).toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
  }
  const plan = await invoke("读取目录并显示文件列表");
  if (plan.status !== "suggested") throw Error(JSON.stringify(plan));
  expect(await invoke("两个并行分支分别读目录", blank(), "draft", { edits: plan.edits }))
    .toMatchObject({ status: "failed", code: "UNSUPPORTED_WORKFLOW" });
});

it("inserts before an exact processor and updates a unique action without changing unrelated modules", { timeout: 20000 }, async () => {
  const first = await apply("读入观测站列表，去重，按海拔排序，显示结果");
  const changed = await apply("把排序改成按名称降序", first.printed, "modify");
  expect(changed.plan.edits).toHaveLength(1);
  expect(changed.steps[2].description).toContain("按名称降序");
  expect(changed.steps[1]).toEqual(first.steps[1]);
  const next = await apply("在节点 stage-2 之前添加筛选无效记录", changed.printed, "modify");
  expect(next.steps[2].description).toContain("筛选无效记录");
  expect(next.steps[3].description).toBe(changed.steps[2].description);
  expect(next.steps[3].inputBindings[0].sourceNodeId).toBe(next.steps[2].nodeId);
  expect(await invoke("在节点 missing 之前添加筛选", next.printed, "modify")).toMatchObject({ status: "failed" });
  const a = await apply("再增加按编号排序", next.printed, "modify");
  expect(await invoke("把排序改成按名称升序", a.printed, "modify")).toMatchObject({ status: "failed", code: "CHANGE_UNCLEAR" });
});

it("preserves manual port names on insertion and reconnects only the requested typed data", async () => {
  const draft = await apply("读取文件列表，排序，显示结果");
  const chart = JSON.parse(draft.printed);
  for (const node of chart.nodes)
    for (const port of node.ports) if (port.name === "items") port.name = "entries";
  const changed = await apply("添加去重", JSON.stringify(chart), "modify");
  expect(changed.steps.at(-2)?.outputs.map(port => port.name)).toContain("entries");
  const after = JSON.parse(changed.printed);
  after.edges = after.edges.filter((edge: { kind: string }) => edge.kind !== "data");
  const replay = await invoke("连接列表端口", JSON.stringify(after), "connect");
  if (replay.status !== "suggested") throw Error(JSON.stringify(replay));
  expect(replay.edits).toHaveLength(changed.steps.length - 1);
  for (const edit of replay.edits) expect(edit).toMatchObject({ kind: "add-edge", from: { portId: "items-out" } });
});

it("uses surviving data links to recover a control edge without guessing when both are absent", async () => {
  const draft = await apply("读入名单，去重，排序，显示结果");
  const chart = JSON.parse(draft.printed);
  const missing = chart.edges.find((e: { kind: string; source: { nodeId: string } }) =>
    e.kind === "control" && e.source.nodeId === "stage-1");
  chart.edges.splice(chart.edges.indexOf(missing), 1);
  chart.nodes.reverse();
  const repaired = await apply("补齐控制流", JSON.stringify(chart), "connect");
  expect(repaired.plan.edits).toEqual([{ kind: "add-edge", edgeId: expect.any(String), from: missing.source, to: missing.target }]);
  chart.edges = chart.edges.filter((edge: { source: { nodeId: string } }) => edge.source.nodeId !== "stage-1");
  expect(await invoke("补齐控制流", JSON.stringify(chart), "connect"))
    .toMatchObject({ status: "failed", code: "AMBIGUOUS_PORTS" });
});

it("infers missing typed links only along the unique control path", async () => {
  const draft = await apply("读取价格，换算货币，显示结果");
  const graph = JSON.parse(draft.printed);
  const missing = graph.edges.find((e: {source: {portId: string}}) => e.source.portId === "value-out");
  graph.edges.splice(graph.edges.indexOf(missing), 1);
  graph.nodes.reverse();
  const repaired = await apply("补全所有连线", JSON.stringify(graph), "connect");
  expect(repaired.plan.edits).toEqual([{ kind: "add-edge", edgeId: expect.any(String), from: missing.source, to: missing.target }]);
});
