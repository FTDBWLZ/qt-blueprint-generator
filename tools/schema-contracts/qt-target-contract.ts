// Closed, declarative Qt Widgets target identity and type-mapping contract.
// Pure metadata and exact lookup functions only: no plugin execution, no fake trust pins,
// no coercions, and no mutable runtime collection exports.
//
// Opaque metadata policy:
// - Document-level presentation metadata (`projectName`, top-level `extensions`, `layout`) is
//   stripped by TrustedCoreCompiler before UnitCoreIR projection and never affects unitIrSha256
//   or QtTargetAdapter lowering.
// - Any extra or opaque field preserved inside UnitCoreIR participates in unitIrSha256 as
//   semantic data. Because QtTargetAdapter implements closed linear execution semantics matching
//   C++ RuntimeAssembler, it never silently ignores unknown semantic fields: unknown keys on
//   `unit.unit`, `unit.unit.settings`, `unit.pluginLocks`, `node`, `node.properties`, `port`,
//   `edge`, and `edge.source`/`edge.target` are diagnosed and rejected fail-closed.

export const QT_PLUGIN_ID = "org.blueprint.qt" as const;
export const CORE_PLUGIN_ID = "org.blueprint.core" as const;
export const QT_WIDGETS_TARGET_ID = "org.blueprint.qt/widgets" as const;
export const QT_TARGET_IR_VERSION = "1.0-draft" as const;
export const QT_SUPPORTED_CORE_IR_VERSION = "1.0-draft" as const;
export const QT_CONTROL_FLOW_TYPE_ID = "org.blueprint.core/control-flow@1" as const;
export const QT_RUNTIME_MODEL = "linear-widgets-v1" as const;

export const QT_NODE_TYPE_IDS = Object.freeze({
  Start: "org.blueprint.qt/start",
  End: "org.blueprint.qt/end",
  LogicModule: "org.blueprint.qt/logic-module",
  UiPage: "org.blueprint.qt/ui-page",
} as const);

// The bundled pipeline declares concrete source, processor and page types.
// Resolve only these exact IDs. They retain their source identity in the IR,
// but execute through the same two runtime contracts as the original library.
export const QT_PIPELINES = Object.freeze({
  count: { source: QT_NODE_TYPE_IDS.LogicModule, transform: "org.blueprint.qt/transform", page: QT_NODE_TYPE_IDS.UiPage, port: "count", type: "int" },
  value: { source: "org.blueprint.qt/value-source", transform: "org.blueprint.qt/value-transform", page: "org.blueprint.qt/value-page", port: "value", type: "double" },
  list: { source: "org.blueprint.qt/list-source", transform: "org.blueprint.qt/list-transform", page: "org.blueprint.qt/list-page", port: "items", type: "QStringList" },
  bytes: { source: "org.blueprint.qt/bytes-source", transform: "org.blueprint.qt/bytes-transform", page: "org.blueprint.qt/bytes-page", port: "bytes", type: "QByteArray" },
  record: { source: "org.blueprint.qt/record-source", transform: "org.blueprint.qt/record-transform", page: "org.blueprint.qt/record-page", port: "record", type: "QVariantMap" },
} as const);
export type Pipeline = (typeof QT_PIPELINES)[keyof typeof QT_PIPELINES];
export type QtModuleTypeId = Pipeline["source" | "transform" | "page"];
export type QtNodeKind = keyof typeof QT_NODE_TYPE_IDS;
export type QtNodeTypeId = (typeof QT_NODE_TYPE_IDS)[QtNodeKind] | QtModuleTypeId;

export const QT_DATA_TYPES = Object.freeze([
  Object.freeze({ typeId: "org.blueprint.qt/bool@1", qtType: "bool", qtMetaType: "QMetaType::Bool" }),
  Object.freeze({ typeId: "org.blueprint.qt/int@1", qtType: "int", qtMetaType: "QMetaType::Int" }),
  Object.freeze({ typeId: "org.blueprint.qt/double@1", qtType: "double", qtMetaType: "QMetaType::Double" }),
  Object.freeze({ typeId: "org.blueprint.qt/QString@1", qtType: "QString", qtMetaType: "QMetaType::QString" }),
  Object.freeze({ typeId: "org.blueprint.qt/QByteArray@1", qtType: "QByteArray", qtMetaType: "QMetaType::QByteArray" }),
  Object.freeze({ typeId: "org.blueprint.qt/QStringList@1", qtType: "QStringList", qtMetaType: "QMetaType::QStringList" }),
  Object.freeze({ typeId: "org.blueprint.qt/QVariantList@1", qtType: "QVariantList", qtMetaType: "QMetaType::QVariantList" }),
  Object.freeze({ typeId: "org.blueprint.qt/QVariantMap@1", qtType: "QVariantMap", qtMetaType: "QMetaType::QVariantMap" }),
  Object.freeze({ typeId: "org.blueprint.qt/QVariant@1", qtType: "QVariant", qtMetaType: "QMetaType::UnknownType" }),
] as const);

export type QtDataTypeMapping = (typeof QT_DATA_TYPES)[number];
export type QtDataTypeId = QtDataTypeMapping["typeId"];
export type QtRuntimePortType = QtDataTypeMapping["qtType"];
export type QtMetaTypeConstant = QtDataTypeMapping["qtMetaType"];

export const QT_DATA_TYPE_IDS: readonly QtDataTypeId[] = Object.freeze(
  QT_DATA_TYPES.map(entry => entry.typeId),
);

// Private runtime lookup tables: never exported directly so callers cannot mutate allowlists.
const nodeKindByTypeId = new Map<string, QtNodeKind>(
  (Object.entries(QT_NODE_TYPE_IDS) as [QtNodeKind, QtNodeTypeId][]).map(([kind, typeId]) => [typeId, kind]),
);

for (const pipeline of Object.values(QT_PIPELINES)) {
  Object.freeze(pipeline);
  nodeKindByTypeId.set(pipeline.source, "LogicModule");
  nodeKindByTypeId.set(pipeline.transform, "LogicModule");
  nodeKindByTypeId.set(pipeline.page, "UiPage");
}

const dataTypeById = new Map<string, QtDataTypeMapping>(
  QT_DATA_TYPES.map(entry => [entry.typeId, entry]),
);

export function resolveQtNodeKind(typeId: string): QtNodeKind | undefined {
  return nodeKindByTypeId.get(typeId);
}

export function isSupportedQtNodeTypeId(typeId: string): typeId is QtNodeTypeId {
  return nodeKindByTypeId.has(typeId);
}

export function resolveQtDataType(typeId: string): QtDataTypeMapping | undefined {
  return dataTypeById.get(typeId);
}

export function isSupportedQtDataTypeId(typeId: string): typeId is QtDataTypeId {
  return dataTypeById.has(typeId);
}

export const QT_ADAPTER_DIAGNOSTIC_CODES = Object.freeze({
  UNTRUSTED_PROJECTION: "QT_UNTRUSTED_PROJECTION",
  CORE_IR_VERSION_UNSUPPORTED: "QT_CORE_IR_VERSION_UNSUPPORTED",
  TARGET_UNSUPPORTED: "QT_TARGET_UNSUPPORTED",
  MULTI_UNIT_UNSUPPORTED: "QT_MULTI_UNIT_UNSUPPORTED",
  CHANNELS_UNSUPPORTED: "QT_CHANNELS_UNSUPPORTED",
  DRIVER_BINDINGS_UNSUPPORTED: "QT_DRIVER_BINDINGS_UNSUPPORTED",
  UNIT_SETTINGS_UNSUPPORTED: "QT_UNIT_SETTINGS_UNSUPPORTED",
  UNSUPPORTED_EXTRA_FIELD: "QT_UNSUPPORTED_EXTRA_FIELD",
  NODE_TYPE_UNSUPPORTED: "QT_NODE_TYPE_UNSUPPORTED",
  NODE_ID_INVALID: "QT_NODE_ID_INVALID",
  MODULE_ID_INVALID: "QT_MODULE_ID_INVALID",
  MODULE_ID_CASE_COLLISION: "QT_MODULE_ID_CASE_COLLISION",
  NODE_PROPERTIES_INVALID: "QT_NODE_PROPERTIES_INVALID",
  START_NODE_COUNT: "QT_START_NODE_COUNT",
  END_NODE_COUNT: "QT_END_NODE_COUNT",
  UI_PAGE_COUNT: "QT_UI_PAGE_COUNT",
  EVENT_UNSUPPORTED: "QT_EVENT_UNSUPPORTED",
  CONTROL_TYPE_UNSUPPORTED: "QT_CONTROL_TYPE_UNSUPPORTED",
  CONTROL_PORT_CONTRACT: "QT_CONTROL_PORT_CONTRACT",
  PORT_FORBIDDEN: "QT_PORT_FORBIDDEN",
  DATA_TYPE_UNSUPPORTED: "QT_DATA_TYPE_UNSUPPORTED",
  PORT_NAME_INVALID: "QT_PORT_NAME_INVALID",
  PORT_NAME_DUPLICATE: "QT_PORT_NAME_DUPLICATE",
  EDGE_ID_INVALID: "QT_EDGE_ID_INVALID",
  EDGE_LABEL_UNSUPPORTED: "QT_EDGE_LABEL_UNSUPPORTED",
  EDGE_ENDPOINT_INVALID: "QT_EDGE_ENDPOINT_INVALID",
  CONTROL_FLOW_NOT_LINEAR: "QT_CONTROL_FLOW_NOT_LINEAR",
  CONTROL_FLOW_CYCLE: "QT_CONTROL_FLOW_CYCLE",
  CONTROL_FLOW_DISCONNECTED: "QT_CONTROL_FLOW_DISCONNECTED",
  UI_PAGE_NOT_TERMINAL: "QT_UI_PAGE_NOT_TERMINAL",
  DATA_EDGE_NOT_DIRECT_PREDECESSOR: "QT_DATA_EDGE_NOT_DIRECT_PREDECESSOR",
  DATA_EDGE_TYPE_MISMATCH: "QT_DATA_EDGE_TYPE_MISMATCH",
  DATA_EDGE_RENAME_UNSUPPORTED: "QT_DATA_EDGE_RENAME_UNSUPPORTED",
  DATA_INPUT_UNBOUND: "QT_DATA_INPUT_UNBOUND",
  DATA_INPUT_MULTIPLE_BINDINGS: "QT_DATA_INPUT_MULTIPLE_BINDINGS",
} as const);

export type QtAdapterDiagnosticCode = (typeof QT_ADAPTER_DIAGNOSTIC_CODES)[keyof typeof QT_ADAPTER_DIAGNOSTIC_CODES];
