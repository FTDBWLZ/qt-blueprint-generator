// A capability describes an operation, never a whole application. The plan is
// assembled in input order; free-form clauses and their parameters survive as
// requirements even when the vocabulary only identifies their neighbours.
import type { BlueprintWireEdit } from "./blueprint-document-protocol.js";
import type { BlueprintNodeData } from "./blueprint-document-reader.js";
import { QT_NODE_TYPE_IDS as Qt, QT_PIPELINES, resolveQtNodeKind, type Pipeline } from "./qt-target-contract.js";
import type { Chart, PlanFailure } from "./qt-suggestions.js";

type Plan = BlueprintWireEdit[] | PlanFailure;
type Role = "source" | "process" | "page";
type Action = { role: Role; name: string; detail: string };
interface Capability {
  role: Role;
  match: RegExp;
  title: [string, string];
}

// Match actions, including their object if available, before falling back to
// generic verbs. Use these labels for navigation; descriptions keep the exact
// operation, constraints, units, thresholds and subject of each clause.
const aggregate = /统计|聚合|平均|汇总|求和|合计|分组|最大值|最小值|峰值|中位数|\b(?:aggregate|average|summari[sz]e|group|sum|maximum|minimum|median|peak)\b/i;
const collection = /排序|升序|降序|去重|逐(?:行|条|项|个)|每(?:个|条|项|件)|所有.{1,12}(?:项|记录|数据)|\b(?:CSV|TSV|sort|deduplicate|duplicates?|for each|per row|rows|entries)\b/i;
const multipleMeasures = /(?:采集|读取|测量|监测|记录|录入|获取|接收|输入).{0,20}(?:[二两三四五六七八九十]|[2-9]|多)\s*个?(?:方向|通道|轴|维|路|指标|测点|变量|读数|小数|数值|整数|浮点数|样本|操作数|数字?)|\b(?:two|three|multiple|[2-9])[- ](?:axes|dimensions|channels|directions|sensors|numbers|decimals|operands|readings|measurements|(?:numeric |decimal )?values)\b/i;

const capabilities: Capability[] = [
  { role: "page", match: /显示|可视化|展示|绘制|预览|呈现|界面|窗口|仪表盘|输出到(?:表格|图表)|\b(?:show|display|render|visuali[sz]e|preview|plot|dashboard|window|page)\b/i, title: ["View", "结果界面"] },
  { role: "process", match: /去重|重复|唯一值|\b(?:deduplicate|duplicates?|distinct|unique)\b/i, title: ["Deduplicate", "去除重复项"] },
  { role: "process", match: /排序|升序|降序|排行|按.+排列|\b(?:sort|rank|order by)\b/i, title: ["Sort", "排序"] },
  { role: "process", match: /过滤|筛选|筛去|筛掉|筛除|剔除|拦截|去掉(?=空|无效|异常)|\b(?:filter|exclude|discard|reject)\b/i, title: ["Filter", "筛选"] },
  { role: "process", match: /校验|验证|检查|调试|\b(?:check|verify|validate|debug\w*)\b/i, title: ["Validate", "检查数据"] },
  { role: "process", match: /解析|拆分|分词|解码|提取|分帧|切分|\b(?:parse|split|extract|decode)\b/i, title: ["Parse", "解析数据"] },
  { role: "process", match: /转换|换算|缩放|缩小|放大|格式化|归一化|编码|校准|清理|清除|清掉|裁剪|修剪|润色|\b(?:convert|resize|scale|format|normalize|encode|trim|clean)\b/i, title: ["Transform", "转换数据"] },
  { role: "process", match: /合并|拼接|\b(?:combine|merge|concatenate)\b/i, title: ["Merge", "合并数据"] },
  { role: "process", match: /重试|重新连接|重连|\b(?:retry|reconnect)\b/i, title: ["Retry", "失败重试"] },
  { role: "process", match: aggregate, title: ["Aggregate", "汇总统计"] },
  { role: "process", match: /计算|运算|加减乘除|减去|\b(?:calculat\w*|compute|subtract|divide|multiply|arithmetic)\b/i, title: ["Calculate", "计算"] },
  { role: "process", match: /重命名|改名|命名规则|\brenam\w*/i, title: ["Rename", "生成新名称"] },
  { role: "process", match: /查找|搜索|替换|编辑|修改|标记|标注|插入|\b(?:search|find|replace|edit\w*)\b/i, title: ["Edit", "编辑内容"] },
  { role: "process", match: /浏览|翻页|导航|\b(?:brows\w*|viewer|navigate)\b/i, title: ["Browse", "浏览内容"] },
  { role: "process", match: /告警|报警|预警|提醒|通知|监控|监测|\b(?:warn\w*|alert\w*|notif\w*|monitor\w*)\b/i, title: ["Check status", "监测状态"] },
  { role: "process", match: /记住|持久化|保留上次|\b(?:remember|persist)\b/i, title: ["Save state", "保存状态"] },
  { role: "process", match: /复制|\bcopy\b/i, title: ["Copy", "复制结果"] },
  { role: "process", match: /保存|存储|写入|记录到|归档|导出|备份|\b(?:save|store|archive|export|backup|write|log)\b/i, title: ["Save", "保存结果"] },
  { role: "process", match: /发送|投递|传输|上报|\b(?:send|deliver|transmit|upload)\b/i, title: ["Send", "发送数据"] },
  { role: "source", match: /采集|采样|测量|测得|获取|收集|接收|收取|监听|订阅|录入|输入|\b(?:gather|take in|acquire|collect|sample|receive|listen|subscribe|input|capture)\b/i, title: ["Collect input", "采集输入"] },
  { role: "source", match: /加载|打开|读取|读入|扫描|导入|列出|选取|选择|查询|恢复|从.+?取|\b(?:load|open|read|scan|import|list|select|choose)\b/i, title: ["Load", "读入数据"] },
  { role: "source", match: /连接|客户端|\b(?:connect|client)\b/i, title: ["Connect", "建立连接"] },
  { role: "source", match: /配置|设置|初始化|\b(?:configur\w*|initialize)\b/i, title: ["Configure", "配置参数"] },
];

const unsupported = /并行分支|并发分支|(?:[二两三四五六七八九十]|[2-9])个?分支|分支节点|条件分支|否则|并行执行|循环(?:节点|连线|控制流)|控制流循环|回边|多(?:个)?(?:独立)?(?:页面|窗口|单元)|(?:[二两三四五六七八九十]|[2-9]|\d{2,})\s*个?(?:独立)?(?:页面|窗口)|(?:事件|异步)(?:连线|端口|边)|跨单元|自定义(?:插件|端口类型)|\b(?:parallel (?:branches|tasks|flows)|run in parallel|conditional branch\w*|control[- ]flow (?:loop|cycle)|event (?:edge|port)s?|multi[- ]?(?:unit|page)|(?:two|three|multiple|[2-9]) (?:independent )?(?:pages|windows)|(?:custom|dynamic) (?:plugins|port types))\b/i;
const alternatives = /或者|还是|或是|或(?!许)|\b(?:or|versus)\b/i;
const continuous = /定时|每(?:隔|\s*\d|[一二三四五六七八九十两]*(?:秒|分|小?时|日|天))|轮询|实时|监控|监测|监听|持续|周期|点击|交互|收发|\b(?:every|real[- ]?time|poll\w*|continuous\w*|click|interactive|listen|monitor\w*)\b/i;
// Earliest recognized action wins within a clause. For example "read a log"
// is a load operation; "log a reading" is a save operation.
function oneOf(text: string): Capability | undefined {
  let best: Capability | undefined;
  let position = Infinity;
  for (const capability of capabilities) {
    const index = text.search(capability.match);
    if (index !== -1 && index < position) {
      best = capability;
      position = index;
    }
  }
  return best;
}

const portContext = /端口|输出类型|输入类型|数据类型|\b(?:ports?|input type|output type|data type)\b/i;
const namedTypes = (text: string) =>
  text.match(/\b(?:Q[A-Z]\w+|double|bool|float|(?:q?u?int)(?:(?:8|16|32|64)(?:_t)?)?)\b/g) ?? [];
const payloads = new Map<string, Pipeline>(Object.values(QT_PIPELINES).map(p => [p.type, p]));

// An explicit port declaration takes precedence over domain vocabulary
// such as "list of files", which may describe the source of a numeric result.
export function requestedPayload(text: string): Pipeline | undefined {
  if (!portContext.test(text)) return;
  const type = namedTypes(text).find(value => payloads.has(value));
  return type ? payloads.get(type) : undefined;
}

function unsupportedPorts(text: string): boolean {
  // A pipeline always supplies text and one payload. A pair of numbers
  // can travel in a record, but two physical double ports do not exist.
  if (/(?:两|二|[2-9])\s*个\s*(?:double|int|Q[A-Z]\w+)\s*(?:输入|输出)?端口|\b(?:two|multiple|[2-9])\s+(?:double|int|Q[A-Z]\w+)\s+(?:input |output )?ports\b/i.test(text)) return true;
  const explicit = namedTypes(text);
  if (new Set(explicit.filter(type => payloads.has(type))).size > 1) return true;
  return portContext.test(text) && explicit.some(type => type !== "QString" && !payloads.has(type));
}

// Startup is linear and the page always runs last. A preview followed by
// writing, or any approval gate, must never be reordered into startup.
function firstInteraction(clauses: string[]): number {
  const approval = /^(?:先|待|需)?(?:确认|批准|同意|授权|审批|核准)(?:无误|好了?|了|通过)?$|(?:确认|同意|批准|授权|审批|核准)(?:无误|好了?|了|通过)?(?:以?后|再|才|时|按钮|通过|处理)|(?:等待|请求|用户|人工|手动|点击|按下|等我).{0,12}(?:确认|同意|批准|授权|审批|核准|允许|通过|点头)|\b(?:confirm(?:s|ed|ation)?|approval|approve[ds]?|consent)\b/i;
  const preview = /预览|展示|显示|核对|先看看|\b(?:preview|show|display|review)\b/i;
  const write = /写入|写盘|保存|导出|发送|提交|发布|上传|改名|重命名|删除|覆盖|执行|\b(?:write|save|export|send|submit|publish|upload|rename|delete|overwrite|execute|apply|transfer)\b/i;
  const gate = clauses.findIndex(c => approval.test(c));
  const view = clauses.findIndex(c => preview.test(c));
  if (view < 0 || (gate >= 0 && gate < view)) return gate;
  const rest = clauses[view].slice(clauses[view].search(preview));
  const sameClause = /(?:后|再|才|\bthen\b)/i.test(rest) && write.test(rest);
  return gate >= 0 || sameClause || clauses.slice(view + 1).some(c => write.test(c)) ? view : -1;
}

function pageApproval(text: string, zh: boolean): string {
  return zh ? "在页面内按顺序操作，启动时只准备预览，用户确认后才能执行变更。" + text :
    "Keep these actions in the page. Prepare a preview at startup and require user approval before making changes. " + text;
}

// A specialized planner must preserve any user interaction beyond its
// built-in behavior, including an approval step after pressing a button.
export function deferredInteraction(text: string, zh: boolean): string {
  const clauses = splitRequirements(text);
  const index = firstInteraction(clauses);
  return index < 0 ? "" : " " + pageApproval(clauses.slice(index).join(zh ? "，" : ". "), zh);
}

export function workflowLimit(prompt: string, zh: boolean, allowPageInteraction = false): PlanFailure | undefined {
  if (!allowPageInteraction && firstInteraction(splitRequirements(prompt)) >= 0) return {
    code: "UNSUPPORTED_WORKFLOW", message: zh ?
      "无法核实这些改动是否会在确认前执行。请用离线草稿把需确认的操作留在结果页面，或手动编辑页面职责。" :
      "The proposed changes cannot guarantee the order of confirmation and execution. Use an offline draft or edit the page responsibilities directly.",
  };
  if (domain.bytes.test(prompt) && aggregate.test(prompt) && !domain.list.test(prompt)) return {
    code: "UNSUPPORTED_WORKFLOW", message: zh ?
      "当前字节流程传递 QByteArray，不能自动把它变成数值统计端口。如需数值输出，请选择数值输入。也可以先传递原始字节，稍后手动补充模块内部的统计职责。" :
      "A QByteArray stream cannot become a numeric statistics port automatically. Choose a numeric input, or pass the raw bytes and specify calculations inside the receiving module manually.",
  };
  if (unsupportedPorts(prompt)) return {
    code: "UNSUPPORTED_WORKFLOW", message: zh ?
      "当前规则只支持 QString 文本和一种贯穿流程的数据类型（int、double、QStringList、QByteArray 或 QVariantMap）。请选一种类型，或把格式转换留在模块内部。" :
      "Use QString text and one payload type throughout: int, double, QStringList, QByteArray or QVariantMap. Keep conversions inside a module.",
  };
  if (unsupported.test(prompt)) return {
    code: "UNSUPPORTED_WORKFLOW",
    message: zh ? "Qt Widgets 只支持单单元、顺序启动和一个末尾页面。无法表示并行分支、控制回路、多窗口或事件连线。请改写为单条流程。" :
      "Qt Widgets supports one unit, linear startup and one terminal page. Parallel branches, control loops, multiple windows and event links are unavailable. Describe one sequence.",
  };
  if (alternatives.test(prompt)) return {
    code: "AMBIGUOUS_REQUEST",
    message: zh ? "你希望采用哪个选项？请在上方保留一种方案，或把需要同时执行的步骤按顺序列出，再预览。" :
      "Which option should be used? Keep one alternative above or list the required steps in order, then preview again.",
  };
}

const sensors = [
  /温度|温标|\btemperature\b/i, /湿度|\bhumidity\b/i, /重量|质量|\bweight\b/i,
  /压力|气压|\bpressure\b/i, /流量|\bflow rate\b/i, /电压|\bvoltage\b/i,
  /电流|\bcurrent draw\b/i, /光照|\billuminance\b/i, /速度|\bspeed\b/i,
];
function measurementCount(text: string): number {
  const expanded = text.replace(/温湿度/g, "温度与湿度");
  const count = sensors.filter(rule => rule.test(expanded)).length;
  return count && /进出|供回|上下游|左右两侧|双向/.test(expanded) ? count + 1 : count;
}

const domain = {
  record: /键值|字段|多通道|(?:JSON|QVariantMap)\b|\b(?:key[- ]value|fields|field values|multiple channels)\b/i,
  list: /批量|列表|目录|名单|清单|一批|多条|数组|文件夹|多个文件|逐个文件|文件名|QStringList\b|\b(?:batch|list(?:s)? of|collection of|array of|folders?|director(?:y|ies)|filenames?|multiple files|files)\b/i,
  bytes: /二进制|字节|报文|图像|图片|照片|原始帧|串口|套接字|QByteArray\b|\b(?:bytes?|binary|packets?|frames?|images?|photos?|serial|sockets?|TCP|UDP|COM\d+)\b/i,
  value: /数值|小数|金额|价格|距离|计算|均值|平均|测量|浮点|换算|\b(?:double|decimal|numeric|numbers?|float|price|distance|calculat\w*|average)\b/i,
};

// A coordinated object of acquisition describes related fields even if the
// individual measurements do not appear in our vocabulary. "Collect X and
// Y" differs from "collect X and display it" and "choose X or Y".
function coordinatedInput(clause: string): boolean {
  const acquisition = /(?:采集|采样|测量|录入|接收|监控|监测|获取|读取|输入|\b(?:collect|sample|capture|measure|read|monitor|receive|input)\b)(.+)$/i.exec(clause);
  if (!acquisition) return false;
  const parts = acquisition[1].split(/、|和|与|及|\band\b/i).map(s => s.trim());
  return parts.length > 1 && parts.every(s => s && !oneOf(s));
}

// Split an implicit Chinese source + operation even without punctuation.
// "Read a log file" must stay one action, so English uses explicit conjunctions.
function separateInput(clause: string): string[] {
  const from = /^从(.+?)(?:中|里)(.+)$/.exec(clause);
  if (from && oneOf(from[2])?.role === "process") return ["读取" + from[1], from[2]];
  if (oneOf(clause)?.role !== "source") return [clause];
  let boundary = Infinity;
  for (const capability of capabilities) {
    if (capability.role !== "process") continue;
    const at = clause.search(capability.match);
    if (at > 1 && /[\u4e00-\u9fff]/.test(clause[at])) boundary = Math.min(boundary, at);
  }
  if (!Number.isFinite(boundary)) return [clause];
  return [clause.slice(0, boundary), clause.slice(boundary)];
}

function pipelineFor(text: string): Pipeline {
  const requested = requestedPayload(text);
  if (requested) return requested;
  const measurements = measurementCount(text);
  if (/键值|\b(?:QVariantMap|JSON|key[- ]value)\b/i.test(text)) return QT_PIPELINES.record;
  const preferences = /设置|配置|偏好|参数|选项|\b(?:preferences|settings|options)\b/i.test(text) && /、|和|与|\band\b/i.test(text);
  const groupedValues = /分组|\bgroup\b/i.test(text) && /合计|金额|总数|汇总|\b(?:total|sum|count)\b/i.test(text);
  if (preferences || groupedValues || multipleMeasures.test(text) || measurements > 1 || splitRequirements(text).some(coordinatedInput))
    return QT_PIPELINES.record;
  if (domain.list.test(text) || collection.test(text)) return QT_PIPELINES.list;
  if (domain.record.test(text)) return QT_PIPELINES.record;
  if (domain.bytes.test(text)) return QT_PIPELINES.bytes;
  if (domain.value.test(text) || measurements) return QT_PIPELINES.value;
  return QT_PIPELINES.count;
}

function separateActions(clause: string): string[] {
  const parts: string[] = [];
  for (const phrase of clause.split("、")) {
    // Keep enumerated nouns together as an input. A new verb starts a step.
    if (!parts.length || (oneOf(parts[parts.length - 1]) && oneOf(phrase))) parts.push(phrase);
    else parts[parts.length - 1] += "、" + phrase;
  }
  return parts;
}

function splitRequirements(prompt: string): string[] {
  return prompt
    .replace(/(?:然后|随后|接着|之后|并且|再将|并将|以及|(?<![合兼归拼])并(?![行发])|->|→|\b(?:and then|then|after that|finally)\b)/gi, "\n")
    .replace(/\band\s+(?=(?:sort|rank|deduplicate|remove|filter|check|verify|compute|parse|extract|load|scan|save|store|show|display|render|send|export|write|open|read|copy|convert|edit|replace|log|plot|validate|process|calculate|merge|normalize|trim|combine|summari[sz]e)\b)/gi, "\n")
    .split(/[，,；;\n。!?！？]+|\.\s+/)
    .flatMap(separateActions)
    .map(text => text.trim().replace(/^(?:请|首先|最后|再(?!(?:次|见))|please\s+|first\s+)/i, "").replace(/\.$/, "").trim())
    .filter(Boolean);
}

const titleOnly = /(?:助手|工具|软件|应用|系统|客户端|浏览器|计算器|编辑器|程序|任务)$|\b(?:app|application|tool|assistant|client|viewer|browser|editor|calculator|monitor)\b$/i;
const generic = /^(?:做|制作|帮我做|开发|生成|新建|创建|实现|设计)?(?:一?个)?(?:简单的?|简易的?)?(?:工具|系统|应用|软件|程序|项目|东西|蓝图)?$|^(?:(?:make|build|create|design) )?(?:an? )?(?:simple )?(?:tool|app|application|program|project|blueprint)$/i;

function extractActions(text: string, zh: boolean): { stages: Action[]; page: string[] } | PlanFailure {
  const clauses = splitRequirements(text).flatMap(separateInput);
  let interactive = firstInteraction(clauses);
  // A title may be separated from the input by a colon rather than a comma.
  // Split only a leading label followed by a source, never URLs or parameters.
  const title = /^([^:：]+)[：:]\s*([^/\s].*)$/.exec(clauses[0] ?? "");
  if (interactive > 0 && title && oneOf(title[1])?.role !== "source" && oneOf(title[2])?.role === "source") {
    clauses.splice(0, 1, title[1].trim(), title[2]);
    interactive++;
  }
  const fail = (): PlanFailure => ({
    code: "NEEDS_DETAIL", message: zh ? "需要读入什么、怎样处理、界面显示什么？请补充至少一个具体动作。" :
      "What should the app read, process and display? Add at least one concrete action.",
  });
  if (!clauses.length || clauses.every(s => generic.test(s) || !oneOf(s))) return fail();
  if (clauses.length > 18) return {
    code: "WORKFLOW_TOO_LONG", message: zh ? "一次最多处理 18 条需求。请拆分后分轮补充。" :
      "Preview up to 18 clauses at a time. Split this request into several changes.",
  };
  // A heading describes the whole workflow. Keep it as context, not a
  // duplicate task when the user has also supplied a list of operations.
  const isTitle = titleOnly.test(clauses[0]) && !/(?:能把|按|根据|用于|支持|用来|\b(?:that|which|with|for|to)\b)/i.test(clauses[0]);
  const tail = interactive >= 0 ? clauses.splice(interactive) : [];
  // A leading task label followed by an explicit source can contain a verb
  // (e.g. "send notices"). Never promote it ahead of a later approval gate.
  const taskLabel = tail.length && clauses.length > 1 && oneOf(clauses[0])?.role !== "source"
    && oneOf(clauses[1])?.role === "source";
  const heading = clauses.length && clauses.length + tail.length > 1
    && (isTitle || taskLabel || generic.test(clauses[0])) ? clauses.shift()! : "";
  const stages: Action[] = [], page: string[] = [];
  for (const clause of clauses) {
    const capability = oneOf(clause);
    // Precision and limits belong to the preceding operation. Do not make
    // a phantom processor just because a constraint follows a comma.
    if (!capability && stages.length &&
        /^(?:保留|至多|至少|最多|限制|精度|上限|下限|keep\b|limit to\b|at most\b|at least\b|precision\b)/i.test(clause)) {
      stages[stages.length - 1].detail += (zh ? "，" : ", ") + clause;
      continue;
    }
    if (capability?.role === "page") {
      // Display phrases often contain an operation ("plot the moving
      // average"). Give the calculation its own step before the page.
      if (aggregate.test(clause) && !stages.some(s => aggregate.test(s.detail))) {
        const task = clause.replace(/^.*?(?:显示|绘制|展示|呈现|预览|\b(?:show|display|plot|render)\b)\s*/i, "")
          .split(/和|以及|\band\b/i).find(part => aggregate.test(part));
        stages.push({ role: "process", name: zh ? "汇总统计" : "Aggregate", detail: task?.trim() || clause });
      }
      page.push(clause);
      continue;
    }
    stages.push({
      role: capability?.role ?? "process",
      name: capability?.title[zh ? 1 : 0] ?? (zh ? "处理数据" : "Process data"),
      detail: clause,
    });
  }
  if (tail.length) {
    const instructions = [heading, ...tail].filter(Boolean).join(zh ? "，" : ". ");
    page.push(pageApproval(instructions, zh));
  }
  if (!stages.length && !page.length) return fail();
  if (stages[0]?.role !== "source" || (stages.length === 1 && titleOnly.test(stages[0].detail))) {
    // Noun phrases and transformations imply input preparation. Do not insert
    // a new external integration: leave the input source to the requirements.
    const displayed = page[0] === clauses[0] ? page[0].replace(/^(?:显示|展示|show |display )/i, "") : "";
    const subject = (tail.length ? "" : heading) || displayed || stages[0]?.detail ||
      (tail.length ? (zh ? "待预览的内容" : "the preview") : page[0]);
    stages.unshift({
      role: "source", name: zh ? "准备输入" : "Prepare input",
      detail: zh ? "为「" + subject + "」准备输入和初始状态" : "Prepare inputs and initial state for " + subject,
    });
  } else if (heading && !tail.length && !generic.test(heading)) {
    stages[0].detail = heading + (zh ? "，" : ". ") + stages[0].detail;
  }
  return { stages, page };
}

type Edit = BlueprintWireEdit;
const addNode = (unitId: string, nodeId: string, typeId: string, name: string, description?: string): Edit => ({
  kind: "add-node", unitId, nodeId, typeId, properties: description ? { name, description } : { name },
});
function uniqueId(stem: string, used: Set<string>): string {
  let id = stem;
  for (let i = 2; used.has(id); i++) id = stem + "-" + i;
  used.add(id);
  return id;
}
function wire(ids: Set<string>, source: string, target: string, port: string): Edit {
  return {
    kind: "add-edge", edgeId: uniqueId(source + "-" + target + "-" + port, ids),
    from: { nodeId: source, portId: port + "-out" },
    to: { nodeId: target, portId: port + "-in" },
  };
}
const channels = (flow: Pipeline) => ["flow", "message", flow.port];
export const pipelineUnavailable = (zh: boolean): PlanFailure => ({
  code: "PIPELINE_UNAVAILABLE", message: zh
    ? "此节点库未声明所需的数据处理端口。请用新版内置库新建工程，或按现有端口手动编辑。原工程不会升级。"
    : "This library lacks the required processing ports. Start a project with the new built-in library or edit the available ports manually. Existing projects are not upgraded.",
});
const processDescription = (step: Action, flow: Pipeline, first: boolean, zh: boolean) => {
  const ports = flow.port === "count"
    ? (zh ? "message (QString) 文本和 count (int) 数量" : "message (QString) text and count (int) quantity")
    : "message (QString), " + flow.port + " (" + flow.type + ")";
  const task = step.detail;
  return zh
    ? task + "。 " + (first ? "输出" : "接收上一步的输出，处理后传递") + " " + ports + "。"
    : task + ". " + (first ? "Produce " : "Process the preceding result and pass on ") + ports + ".";
};

export function workflowDraft(unit: string, text: string, zh: boolean, types: ReadonlySet<string>): Plan {
  const result = extractActions(text, zh);
  if ("code" in result) return result;
  const { stages, page } = result;
  const flow = pipelineFor(text);
  if (!types.has(flow.source) || !types.has(flow.page) || (stages.length > 1 && !types.has(flow.transform)))
    return pipelineUnavailable(zh);

  const edits: Edit[] = [addNode(unit, "start", Qt.Start, zh ? "开始" : "Start")];
  const ids = new Set<string>();
  const links: Edit[] = [];
  let previous = "start";
  for (const [index, step] of stages.entries()) {
    const id = index ? "stage-" + index : "input";
    const name = index + 1 + ". " + step.name;
    edits.push(addNode(unit, id, index ? flow.transform : flow.source, name, processDescription(step, flow, !index, zh)));
    for (const port of index ? channels(flow) : ["flow"]) links.push(wire(ids, previous, id, port));
    previous = id;
  }
  const detail = page.join(zh ? "，" : ". ") || (zh ? "显示处理结果和状态" : "Show results and status");
  const interactions = continuous.test(text) ? (zh ?
    "启动流程只执行一次，后续定时更新、交互及状态管理由界面实现。需求：" + text :
    "Startup runs once. Implement recurring updates, interactions and state in the page. Requirement: " + text) : "";
  const description = zh ? detail + "。使用上一步的 message 和 " + flow.port + "。" + interactions :
    detail + ". Use message and " + flow.port + " from the previous step. " + interactions;
  edits.push(addNode(unit, "page", flow.page, zh ? "结果界面" : "Results", description.trim()));
  edits.push(addNode(unit, "end", Qt.End, zh ? "结束" : "End"));
  for (const port of channels(flow)) links.push(wire(ids, previous, "page", port));
  links.push(wire(ids, "page", "end", "flow"));
  return [...edits, ...links];
}

function property(node: BlueprintNodeData, key: string): string {
  const props = node.properties;
  const value = props && typeof props === "object" && !Array.isArray(props) ? (props as Record<string, unknown>)[key] : undefined;
  return typeof value === "string" ? value : "";
}

function amend(chart: Chart, node: BlueprintNodeData, description: string): Edit[] {
  return [{
    kind: "node-property", sourceIndex: chart.nodes.indexOf(node), property: "description",
    valueLiteral: JSON.stringify(description.trim()),
  }];
}

function insertStage(chart: Chart, target: BlueprintNodeData, text: string, zh: boolean, types: ReadonlySet<string>): Plan {
  const flow = Object.values(QT_PIPELINES).find(candidate => candidate.page === target.typeId || candidate.transform === target.typeId);
  if (!flow) return {
    code: "INSERTION_UNCLEAR", message: zh ? "请指定一个接收数据的处理节点或页面。" :
      "Choose a processor or page that accepts data.",
  };
  if (!types.has(flow.transform)) return pipelineUnavailable(zh);
  const priorEdges = chart.edges.filter(e => e.target.nodeId === target.id);
  const prior = chart.nodes.find(n => n.id === priorEdges[0]?.source.nodeId);
  const ports = channels(flow);
  // Rewire only the visible, complete bridge immediately before this node.
  // A disconnected or nonstandard graph must not be silently repaired.
  if (!prior || priorEdges.length !== ports.length ||
      !ports.every(port => priorEdges.some(e => e.source.nodeId === prior.id &&
        e.source.portId === port + "-out" && e.target.portId === port + "-in"))) {
    return {
      code: "INSERTION_UNCLEAR", message: zh ? "请先连接目标节点的所有输入端口，再在它之前增加步骤。" :
        "Connect all target inputs before inserting another step.",
    };
  }
  const name = oneOf(text)?.title[zh ? 1 : 0] ?? (zh ? "补充处理" : "Additional processing");
  const nodeId = uniqueId("stage", new Set(chart.nodes.map(n => n.id.toLowerCase())));
  const ids = new Set(chart.edges.map(edge => edge.id));
  const edits: Edit[] = [addNode(chart.units[0].id, nodeId, flow.transform, name, text)];
  // Match any hand-edited port names. The plugin, not a text prompt, still
  // decides which IDs, data types and directions are legal.
  for (const [portIndex, portId] of ["message-in", flow.port + "-in", "message-out", flow.port + "-out"].entries()) {
    const stem = portId.split("-")[0];
    const before = target.ports.find(p => p.id === stem + "-in");
    if (typeof before?.name === "string" && before.name !== stem) {
      edits.push({ kind: "port-name", sourceIndex: chart.nodes.length, portId, portIndex: 2 + portIndex, value: before.name });
    }
  }
  for (const edge of priorEdges) edits.push({ kind: "remove-edge", edgeId: edge.id });
  for (const port of ports) {
    edits.push(wire(ids, prior.id, nodeId, port));
    edits.push(wire(ids, nodeId, target.id, port));
  }
  return edits;
}

/** Operate on the actual graph, including unsaved manual edits, never a cached conversation. */
export function workflowChange(chart: Chart, prompt: string, zh: boolean, types: ReadonlySet<string>): Plan | undefined {
  const targeted = /^(?:(?:把|将)?节点\s*|(?:set|change|update)\s+(?:the\s+)?node\s+)([\w-]+)\s*(?:的?(?:职责|描述|功能)(?:改为|设为|改成|更新为|[:：])|(?:description|task)\s+to)\s*(.+)$/i.exec(prompt);
  const clarify = (): PlanFailure => ({
    code: "CHANGE_UNCLEAR", message: zh ? "请指定一个现有逻辑节点或页面，例如「将节点 input 的职责改为读取本地文件」。" :
      "Choose one existing logic node or page, e.g. “Change node input description to read local files”.",
  });
  if (targeted) {
    const node = chart.nodes.find(node => node.id === targeted[1]);
    if (!node || !property(node, "description")) return clarify();
    return amend(chart, node, targeted[2]);
  }
  const taskChange = /^(?:(?:把|将)\s*(.+?)(?:的步骤|步骤|功能)?(?:改成|改为|调整为|换成)|(?:change|replace)\s+(?:the )?(.+?)(?: step)?\s+(?:to|with)\s+)(.+)$/i.exec(prompt);
  if (taskChange) {
    const task = oneOf((taskChange[1] ?? taskChange[2]).trim());
    if (task && task.role !== "page") {
      const matches = chart.nodes.filter(n =>
        resolveQtNodeKind(n.typeId) === "LogicModule" && property(n, "description") &&
        task.title.some(name => property(n, "name").replace(/^\d+\.\s*/, "") === name));
      if (matches.length !== 1) return clarify();
      return amend(chart, matches[0], taskChange[3]);
    }
  }
  const before = /^(?:在节点\s*([\w-]+)\s*(?:之前|前)(?:插入|添加|增加|加入)|(?:insert|add)\s+(.+?)\s+before (?:node )?([\w-]+)$)\s*(.*)$/i.exec(prompt);
  if (before) {
    const id = before[1] || before[3];
    const target = chart.nodes.find(n => n.id === id);
    const steps = splitRequirements(before[2] || before[4]);
    if (!target || steps.length !== 1 || generic.test(steps[0])) return clarify();
    return insertStage(chart, target, steps[0], zh, types);
  }
  const pages = chart.nodes.filter(n => resolveQtNodeKind(n.typeId) === "UiPage");
  const pageChange = /^(?:(?:让|在|给|请|再)?(?:页面|界面|窗口)(?:上)?(?:中)?(?:增加|新增|显示|展示|添加|加上|支持)|(?:显示|展示|预览)|(?:display|show|render|preview)\s+|add .+ to (?:the )?(?:page|view|screen))/i.test(prompt);
  if (pageChange) {
    if (pages.length !== 1 || !property(pages[0], "description")) return clarify();
    return amend(chart, pages[0], property(pages[0], "description") + "\n" + prompt);
  }
  const insert = /^(?:(?:请|再|另外|还|继续|并|同时|在页面前)*\s*(?:加上|增加|添加|新增|加入|插入|补充)|(?:also\s+)?(?:add|insert|append|include)\s+)(?:一?个)?\s*(.+)$/i.exec(prompt);
  if (!insert || /^(?:logic|ui|逻辑节点|页面节点|\d+|one|two|three)\b/i.test(insert[1])) return undefined;
  if (pages.length !== 1 || generic.test(insert[1])) return clarify();
  const tasks = splitRequirements(insert[1]);
  if (tasks.length !== 1) return {
    code: "AMBIGUOUS_REQUEST", message: zh ? "请一次补充一个步骤，确认插入位置后再继续。" :
      "Add one step at a time. Confirm its position before continuing.",
  };
  return insertStage(chart, pages[0], tasks[0], zh, types);
}
