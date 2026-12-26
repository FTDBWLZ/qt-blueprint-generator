import { createHash } from "node:crypto";
import type { Diagnostic } from "./semantic-validator.js";
import { TrustedCoreCompiler, type UnitCoreIR } from "./trusted-core-compiler.js";
import {
  CORE_PLUGIN_ID,
  QT_ADAPTER_DIAGNOSTIC_CODES,
  QT_CONTROL_FLOW_TYPE_ID,
  QT_DATA_TYPES,
  QT_DATA_TYPE_IDS,
  QT_NODE_TYPE_IDS,
  QT_PIPELINES,
  QT_PLUGIN_ID,
  QT_RUNTIME_MODEL,
  QT_SUPPORTED_CORE_IR_VERSION,
  QT_TARGET_IR_VERSION,
  QT_WIDGETS_TARGET_ID,
  isSupportedQtDataTypeId,
  isSupportedQtNodeTypeId,
  resolveQtDataType,
  resolveQtNodeKind,
  type QtAdapterDiagnosticCode,
  type QtDataTypeId,
  type QtDataTypeMapping,
  type QtMetaTypeConstant,
  type QtNodeKind,
  type QtModuleTypeId,
  type QtNodeTypeId,
  type QtRuntimePortType,
} from "./qt-target-contract.js";

export {
  CORE_PLUGIN_ID,
  QT_ADAPTER_DIAGNOSTIC_CODES,
  QT_CONTROL_FLOW_TYPE_ID,
  QT_DATA_TYPES,
  QT_DATA_TYPE_IDS,
  QT_NODE_TYPE_IDS,
  QT_PIPELINES,
  QT_PLUGIN_ID,
  QT_RUNTIME_MODEL,
  QT_SUPPORTED_CORE_IR_VERSION,
  QT_TARGET_IR_VERSION,
  QT_WIDGETS_TARGET_ID,
  isSupportedQtDataTypeId,
  isSupportedQtNodeTypeId,
  resolveQtDataType,
  resolveQtNodeKind,
};
export type {
  QtAdapterDiagnosticCode,
  QtDataTypeId,
  QtDataTypeMapping,
  QtMetaTypeConstant,
  QtNodeKind,
  QtNodeTypeId,
  QtRuntimePortType,
};

export type QtLoweringResult<T> =
  | { readonly ok: true; readonly value: T }
  | { readonly ok: false; readonly diagnostics: readonly Diagnostic[] };

export interface QtDataPortIR {
  readonly portId: string;
  readonly name: string;
  readonly sourceTypeId: QtDataTypeId;
  readonly qtType: QtRuntimePortType;
  readonly qtMetaType: QtMetaTypeConstant;
}

export interface QtInputBindingIR {
  readonly edgeId: string;
  readonly targetPortId: string;
  readonly sourceNodeId: string;
  readonly sourcePortId: string;
  readonly name: string;
  readonly sourceTypeId: QtDataTypeId;
  readonly qtType: QtRuntimePortType;
  readonly qtMetaType: QtMetaTypeConstant;
}

export interface QtControlEdgeIR {
  readonly edgeId: string;
  readonly sourceNodeId: string;
  readonly sourcePortId: string;
  readonly targetNodeId: string;
  readonly targetPortId: string;
  readonly typeId: typeof QT_CONTROL_FLOW_TYPE_ID;
}

export interface QtExecutionStepIR {
  readonly order: number;
  readonly nodeId: string;
  readonly kind: "LogicModule" | "UiPage";
  readonly sourceTypeId: QtModuleTypeId;
  readonly nodeDefinitionVersion: string;
  readonly name: string;
  readonly description: string;
  readonly constraints: readonly string[];
  readonly acceptanceCriteria: readonly string[];
  readonly baseClass: "QObject" | "QWidget";
  readonly className: string;
  readonly factoryName: string;
  readonly contractHeaderPath: string;
  readonly inputs: readonly QtDataPortIR[];
  readonly outputs: readonly QtDataPortIR[];
  readonly inputBindings: readonly QtInputBindingIR[];
}

export interface QtTargetIRBody {
  readonly runtimeModel: typeof QT_RUNTIME_MODEL;
  readonly framework: "Qt 6 Widgets";
  readonly languageStandard: "C++17";
  readonly buildSystem: "CMake";
  readonly entryNodeId: string;
  readonly exitNodeId: string;
  readonly terminalPageNodeId: string | null;
  readonly hasUiPage: boolean;
  readonly controlChain: readonly string[];
  readonly controlEdges: readonly QtControlEdgeIR[];
  readonly executionSteps: readonly QtExecutionStepIR[];
}

export interface QtTargetIR {
  readonly targetId: typeof QT_WIDGETS_TARGET_ID;
  readonly targetIrVersion: typeof QT_TARGET_IR_VERSION;
  readonly unitId: string;
  readonly sourceUnitIrSha256: string;
  readonly body: QtTargetIRBody;
}

type UnitNode = UnitCoreIR["nodes"][number];
type UnitPort = UnitNode["ports"][number];
type UnitEdge = UnitCoreIR["edges"][number];
type DiagnosticLocation = Partial<Omit<Diagnostic, "code" | "severity" | "message" | "path">>;

interface ResolvedDataPort {
  readonly port: UnitPort;
  readonly mapping: QtDataTypeMapping;
}

interface ClassifiedNode {
  readonly node: UnitNode;
  readonly kind: QtNodeKind;
  readonly name: string;
  readonly description: string;
  readonly constraints: readonly string[];
  readonly acceptanceCriteria: readonly string[];
  readonly portById: ReadonlyMap<string, UnitPort>;
  readonly rawDataInPorts: readonly UnitPort[];
  readonly dataInPorts: readonly ResolvedDataPort[];
  readonly dataOutPorts: readonly ResolvedDataPort[];
}

const SAFE_MODULE_ID_PATTERN = /^[A-Za-z0-9][A-Za-z0-9_-]{0,79}$/;
const WINDOWS_RESERVED_NAME_PATTERN = /^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])$/i;

// Closed own-key allowlists for semantic records preserved in UnitCoreIR.
// Unknown keys preserved in UnitCoreIR are part of unitIrSha256 and are rejected fail-closed.
const ALLOWED_UNIT_KEYS = new Set(["id", "targetId", "pluginId", "settings"]);
const ALLOWED_PLUGIN_LOCK_KEYS = new Set(["pluginId", "package", "version", "sha256", "pluginApiVersion"]);
const ALLOWED_NODE_KEYS = new Set(["id", "unitId", "typeId", "nodeDefinitionVersion", "properties", "ports"]);
const ALLOWED_PORT_KEYS = new Set(["id", "name", "direction", "kind", "typeId"]);
const ALLOWED_CONTROL_EDGE_KEYS = new Set(["id", "kind", "source", "target", "label"]);
const ALLOWED_DATA_EDGE_KEYS = new Set(["id", "kind", "source", "target"]);
const ALLOWED_ENDPOINT_KEYS = new Set(["nodeId", "portId"]);
const ALLOWED_CONTROL_NODE_PROPERTY_KEYS = new Set(["name", "description"]);
const ALLOWED_MODULE_PROPERTY_KEYS = new Set(["name", "description", "constraints", "acceptanceCriteria"]);

function compare(a: string, b: string): number {
  return a < b ? -1 : a > b ? 1 : 0;
}

function compareOptional(a: string | undefined, b: string | undefined): number {
  if (a === b) return 0;
  if (a === undefined) return -1;
  if (b === undefined) return 1;
  return compare(a, b);
}

function compareDiagnostics(a: Diagnostic, b: Diagnostic): number {
  return (
    compare(a.code, b.code) ||
    compare(a.path, b.path) ||
    compareOptional(a.unitId, b.unitId) ||
    compareOptional(a.nodeId, b.nodeId) ||
    compareOptional(a.portId, b.portId) ||
    compareOptional(a.edgeId, b.edgeId) ||
    compareOptional(a.channelId, b.channelId) ||
    compareOptional(a.driverBindingId, b.driverBindingId) ||
    compareOptional(a.pluginId, b.pluginId) ||
    compare(a.message, b.message)
  );
}

function tupleKey(...parts: string[]): string {
  return JSON.stringify(parts);
}

function hasOwn(record: object, key: string): boolean {
  return Object.prototype.hasOwnProperty.call(record, key);
}

function isPlainObject(value: unknown): value is Readonly<Record<string, unknown>> {
  if (value === null || typeof value !== "object" || Array.isArray(value)) return false;
  const proto = Object.getPrototypeOf(value);
  return proto === Object.prototype || proto === null;
}

// QString::trimmed uses QChar::isSpace, which follows Unicode White_Space.
function isQtBlank(text: string): boolean {
  return /^\p{White_Space}*$/u.test(text);
}

function isValidUtf16Text(text: string): boolean {
  for (let index = 0; index < text.length; index++) {
    const code = text.charCodeAt(index);
    if (code >= 0xd800 && code <= 0xdbff) {
      index++;
      if (index >= text.length) return false;
      const low = text.charCodeAt(index);
      if (low < 0xdc00 || low > 0xdfff) return false;
    } else if (code >= 0xdc00 && code <= 0xdfff) {
      return false;
    }
  }
  return true;
}

function isValidUtf16StringArray(value: unknown): value is readonly string[] {
  return Array.isArray(value) && value.every(item => typeof item === "string" && isValidUtf16Text(item));
}

/** Matches C++ WorkspaceIo::safeId(const QString &id) exactly. */
function isSafeModuleId(id: string): boolean {
  return SAFE_MODULE_ID_PATTERN.test(id) && !WINDOWS_RESERVED_NAME_PATTERN.test(id);
}

/** Matches C++ RuntimeAssembler / ProjectScaffolder factory hash derivation exactly. */
function moduleHash16(nodeId: string): string {
  return createHash("sha256").update(nodeId, "utf8").digest("hex").slice(0, 16);
}

function deepFreeze<T>(value: T): T {
  const stack: unknown[] = [value];
  while (stack.length > 0) {
    const current = stack.pop();
    if (current && typeof current === "object" && !Object.isFrozen(current)) {
      Object.freeze(current);
      for (const child of Object.values(current)) stack.push(child);
    }
  }
  return value;
}

function makeDiagnostic(code: QtAdapterDiagnosticCode, message: string, path: string, location: DiagnosticLocation = {}): Diagnostic {
  return { code, severity: "error", message, path, ...location };
}

function fail(diagnostics: readonly Diagnostic[]): QtLoweringResult<QtTargetIR> {
  return deepFreeze({ ok: false as const, diagnostics: [...diagnostics].sort(compareDiagnostics) });
}

function findUnsupportedKeys(record: object, allowed: ReadonlySet<string>): string[] {
  return Object.keys(record).filter(key => !allowed.has(key)).sort(compare);
}

function hasControlCycle(nodeIds: readonly string[], outgoing: ReadonlyMap<string, readonly UnitEdge[]>): string | undefined {
  // 0 = unvisited, 1 = visiting, 2 = visited
  const color = new Map<string, number>();
  for (const startId of nodeIds) {
    if ((color.get(startId) ?? 0) !== 0) continue;
    const stack: { nodeId: string; edgeIndex: number }[] = [{ nodeId: startId, edgeIndex: 0 }];
    color.set(startId, 1);
    while (stack.length > 0) {
      const frame = stack[stack.length - 1];
      const edges = outgoing.get(frame.nodeId) ?? [];
      if (frame.edgeIndex >= edges.length) {
        color.set(frame.nodeId, 2);
        stack.pop();
        continue;
      }
      const nextId = edges[frame.edgeIndex++].target.nodeId;
      const nextColor = color.get(nextId) ?? 0;
      if (nextColor === 0) {
        color.set(nextId, 1);
        stack.push({ nodeId: nextId, edgeIndex: 0 });
      } else if (nextColor === 1) {
        return nextId;
      }
    }
  }
  return undefined;
}

/**
 * Closed-semantics Qt Widgets target adapter.
 *
 * Accepts only trusted compiled UnitCoreIR projections produced by TrustedCoreCompiler.project()
 * and lowers them to deterministic QtTargetIR mirroring C++ RuntimeAssembler and ProjectScaffolder.
 *
 * Opaque metadata policy:
 * - Document-level presentation data (projectName, top-level extensions, layout) is excluded before
 *   UnitCoreIR projection and never affects unitIrSha256 or lowering.
 * - Any extra/opaque field preserved inside UnitCoreIR is semantic in Core and therefore diagnosed
 *   and rejected fail-closed rather than silently dropped.
 *
 * Does not execute plugins, emit files, or alter Schema 1 / legacy / runtime / manifest contracts.
 */
export class QtTargetAdapter {
  static readonly targetId = QT_WIDGETS_TARGET_ID;
  static readonly targetIrVersion = QT_TARGET_IR_VERSION;

  static lower(unit: UnitCoreIR): QtLoweringResult<QtTargetIR> {
    if (!TrustedCoreCompiler.isTrustedUnitProjection(unit)) {
      return fail([
        makeDiagnostic(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNTRUSTED_PROJECTION,
          "QtTargetAdapter.lower accepts only trusted UnitCoreIR projections produced by TrustedCoreCompiler.project",
          "/unit",
        ),
      ]);
    }

    const unitId = unit.unit.id;
    const diagnostics: Diagnostic[] = [];
    const add = (code: QtAdapterDiagnosticCode, message: string, path: string, location: DiagnosticLocation = {}) => {
      diagnostics.push(makeDiagnostic(code, message, path, { unitId, ...location }));
    };

    if (unit.coreIrVersion !== QT_SUPPORTED_CORE_IR_VERSION) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.CORE_IR_VERSION_UNSUPPORTED,
        `Unsupported Core IR version '${unit.coreIrVersion}'; expected '${QT_SUPPORTED_CORE_IR_VERSION}'`,
        "/coreIrVersion",
      );
      return fail(diagnostics);
    }

    const isQtTarget = unit.unit.targetId === QT_WIDGETS_TARGET_ID && unit.unit.pluginId === QT_PLUGIN_ID;
    if (!isQtTarget) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.TARGET_UNSUPPORTED,
        `QtTargetAdapter supports only target '${QT_WIDGETS_TARGET_ID}' provided by '${QT_PLUGIN_ID}'`,
        "/unit",
        { pluginId: unit.unit.pluginId },
      );
    }

    if (unit.sourceUnitCount !== 1) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.MULTI_UNIT_UNSUPPORTED,
        `Qt linear runtime supports only single-unit blueprints (sourceUnitCount=${unit.sourceUnitCount})`,
        "/unit",
      );
    }

    for (const channel of [...unit.channelBoundaries].sort((a, b) => compare(a.id, b.id))) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.CHANNELS_UNSUPPORTED,
        `Qt linear runtime does not support cross-unit channel '${channel.id}'`,
        `/channelBoundaries/${channel.id}`,
        { channelId: channel.id },
      );
    }

    for (const driver of [...unit.driverBindingRefs].sort((a, b) => compare(a.id, b.id))) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.DRIVER_BINDINGS_UNSUPPORTED,
        `Qt linear runtime does not support driver binding '${driver.id}'`,
        `/driverBindingRefs/${driver.id}`,
        { driverBindingId: driver.id },
      );
    }

    if (!isPlainObject(unit.unit.settings) || Object.keys(unit.unit.settings).length > 0) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.UNIT_SETTINGS_UNSUPPORTED,
        "Qt widgets target supports only empty unit settings ({})",
        "/unit/settings",
      );
    }

    for (const extraKey of findUnsupportedKeys(unit.unit, ALLOWED_UNIT_KEYS)) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
        `Qt widgets target does not support extra unit field '${extraKey}'`,
        `/unit/${extraKey}`,
      );
    }

    for (const lock of [...unit.pluginLocks].sort((a, b) => compare(a.pluginId, b.pluginId))) {
      for (const extraKey of findUnsupportedKeys(lock, ALLOWED_PLUGIN_LOCK_KEYS)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
          `Qt widgets target does not support extra field '${extraKey}' on plugin lock '${lock.pluginId}'`,
          `/pluginLocks/${lock.pluginId}/${extraKey}`,
          { pluginId: lock.pluginId },
        );
      }
    }

    if (!isQtTarget) {
      return fail(diagnostics);
    }

    const sortedNodes = [...unit.nodes].sort((a, b) => compare(a.id, b.id));
    const allUnitNodeIds = new Set(sortedNodes.map(n => n.id));
    const classifiedNodes = new Map<string, ClassifiedNode>();
    const startNodes: ClassifiedNode[] = [];
    const endNodes: ClassifiedNode[] = [];
    const uiPageNodes: ClassifiedNode[] = [];
    const moduleCaseIds = new Map<string, string>();

    for (const node of sortedNodes) {
      const nodePath = `/nodes/${node.id}`;
      const nodeLoc: DiagnosticLocation = { nodeId: node.id };

      if (node.unitId !== unitId) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.TARGET_UNSUPPORTED,
          `Projected node '${node.id}' belongs to unit '${node.unitId}' instead of '${unitId}'`,
          nodePath,
          nodeLoc,
        );
        continue;
      }

      for (const extraKey of findUnsupportedKeys(node, ALLOWED_NODE_KEYS)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
          `Qt widgets target does not support extra field '${extraKey}' on node '${node.id}'`,
          `${nodePath}/${extraKey}`,
          nodeLoc,
        );
      }

      const kind = resolveQtNodeKind(node.typeId);
      if (!kind) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.NODE_TYPE_UNSUPPORTED,
          `Qt linear runtime supports only Start, LogicModule, terminal UiPage, and End; unsupported typeId '${node.typeId}'`,
          nodePath,
          nodeLoc,
        );
        continue;
      }

      if (kind === "LogicModule" || kind === "UiPage") {
        if (!isSafeModuleId(node.id)) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.MODULE_ID_INVALID,
            `Runtime module ID '${node.id}' must be a portable single path segment`,
            nodePath,
            nodeLoc,
          );
        } else {
          const folded = node.id.toLowerCase();
          const existing = moduleCaseIds.get(folded);
          if (existing !== undefined) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.MODULE_ID_CASE_COLLISION,
              `Runtime module ID '${node.id}' collides case-insensitively with '${existing}'`,
              nodePath,
              nodeLoc,
            );
          } else {
            moduleCaseIds.set(folded, node.id);
          }
        }
      } else if (isQtBlank(node.id) || !isValidUtf16Text(node.id)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.NODE_ID_INVALID,
          `Qt ${kind} node ID must be nonempty valid UTF-16 text`,
          nodePath,
          nodeLoc,
        );
      }

      let name = "";
      let description = "";
      let constraints: readonly string[] = [];
      let acceptanceCriteria: readonly string[] = [];

      if (!isPlainObject(node.properties)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
          `Node '${node.id}' properties must be a JSON object`,
          `${nodePath}/properties`,
          nodeLoc,
        );
      } else {
        const allowedPropertyKeys =
          kind === "LogicModule" || kind === "UiPage" ? ALLOWED_MODULE_PROPERTY_KEYS : ALLOWED_CONTROL_NODE_PROPERTY_KEYS;
        for (const extraProp of findUnsupportedKeys(node.properties, allowedPropertyKeys)) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
            `Qt ${kind} '${node.id}' does not support semantic property '${extraProp}'`,
            `${nodePath}/properties/${extraProp}`,
            nodeLoc,
          );
        }

        const hasName = hasOwn(node.properties, "name");
        const hasDescription = hasOwn(node.properties, "description");
        const rawName = hasName ? node.properties.name : undefined;
        const rawDescription = hasDescription ? node.properties.description : undefined;

        if (kind === "LogicModule" || kind === "UiPage") {
          if (typeof rawName !== "string" || isQtBlank(rawName) || !isValidUtf16Text(rawName)) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
              `Qt ${kind} '${node.id}' requires a nonempty valid UTF-16 string property 'name'`,
              `${nodePath}/properties`,
              nodeLoc,
            );
          } else {
            name = rawName;
          }
          if (typeof rawDescription !== "string" || isQtBlank(rawDescription) || !isValidUtf16Text(rawDescription)) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
              `Qt ${kind} '${node.id}' requires a nonempty valid UTF-16 string property 'description'`,
              `${nodePath}/properties`,
              nodeLoc,
            );
          } else {
            description = rawDescription;
          }
          if (hasOwn(node.properties, "constraints")) {
            const rawConstraints = node.properties.constraints;
            if (!isValidUtf16StringArray(rawConstraints)) {
              add(
                QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
                `Qt ${kind} '${node.id}' property 'constraints' must be an array of valid UTF-16 strings`,
                `${nodePath}/properties/constraints`,
                nodeLoc,
              );
            } else {
              constraints = [...rawConstraints];
            }
          }
          if (hasOwn(node.properties, "acceptanceCriteria")) {
            const rawCriteria = node.properties.acceptanceCriteria;
            if (!isValidUtf16StringArray(rawCriteria)) {
              add(
                QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
                `Qt ${kind} '${node.id}' property 'acceptanceCriteria' must be an array of valid UTF-16 strings`,
                `${nodePath}/properties/acceptanceCriteria`,
                nodeLoc,
              );
            } else {
              acceptanceCriteria = [...rawCriteria];
            }
          }
        } else {
          if (hasName && (typeof rawName !== "string" || !isValidUtf16Text(rawName))) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
              `Qt ${kind} '${node.id}' optional property 'name' must be valid UTF-16 text`,
              `${nodePath}/properties`,
              nodeLoc,
            );
          } else if (typeof rawName === "string") {
            name = rawName;
          }
          if (hasDescription && (typeof rawDescription !== "string" || !isValidUtf16Text(rawDescription))) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.NODE_PROPERTIES_INVALID,
              `Qt ${kind} '${node.id}' optional property 'description' must be valid UTF-16 text`,
              `${nodePath}/properties`,
              nodeLoc,
            );
          } else if (typeof rawDescription === "string") {
            description = rawDescription;
          }
        }
      }

      const sortedPorts = [...node.ports].sort((a, b) => compare(a.id, b.id));
      const portById = new Map<string, UnitPort>();
      const controlInPorts: UnitPort[] = [];
      const controlOutPorts: UnitPort[] = [];
      const rawDataInPorts: UnitPort[] = [];
      const dataInPorts: ResolvedDataPort[] = [];
      const dataOutPorts: ResolvedDataPort[] = [];
      const inputNames = new Set<string>();
      const outputNames = new Set<string>();

      for (const port of sortedPorts) {
        portById.set(port.id, port);
        const portPath = `${nodePath}/ports/${port.id}`;
        const portLoc: DiagnosticLocation = { nodeId: node.id, portId: port.id };

        for (const extraKey of findUnsupportedKeys(port, ALLOWED_PORT_KEYS)) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
            `Qt widgets target does not support extra field '${extraKey}' on port '${port.id}'`,
            `${portPath}/${extraKey}`,
            portLoc,
          );
        }

        if (port.kind === "event") {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.EVENT_UNSUPPORTED,
            `Qt linear runtime does not support event port '${port.id}' on node '${node.id}'`,
            portPath,
            portLoc,
          );
          continue;
        }

        if (port.kind === "control") {
          if (port.typeId !== QT_CONTROL_FLOW_TYPE_ID) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_TYPE_UNSUPPORTED,
              `Control port '${port.id}' on node '${node.id}' must use exact type '${QT_CONTROL_FLOW_TYPE_ID}'`,
              portPath,
              portLoc,
            );
          }
          if (port.direction === "in") controlInPorts.push(port);
          else controlOutPorts.push(port);
          continue;
        }

        // port.kind === "data"
        if (kind === "Start" || kind === "End") {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.PORT_FORBIDDEN,
            `Qt ${kind} node '${node.id}' cannot declare data port '${port.id}'`,
            portPath,
            portLoc,
          );
          continue;
        }

        if (kind === "UiPage" && port.direction === "out") {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.PORT_FORBIDDEN,
            `Qt terminal UiPage '${node.id}' cannot declare output data port '${port.id}'`,
            portPath,
            portLoc,
          );
          continue;
        }

        if (port.direction === "in") rawDataInPorts.push(port);

        let portValid = true;
        if (isQtBlank(port.name) || !isValidUtf16Text(port.name)) {
          portValid = false;
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.PORT_NAME_INVALID,
            `Qt data port '${port.id}' on node '${node.id}' must have a nonempty valid UTF-16 name`,
            portPath,
            portLoc,
          );
        } else {
          const seenNames = port.direction === "in" ? inputNames : outputNames;
          if (seenNames.has(port.name)) {
            portValid = false;
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.PORT_NAME_DUPLICATE,
              `Duplicate ${port.direction} data port name '${port.name}' on node '${node.id}'`,
              portPath,
              portLoc,
            );
          } else {
            seenNames.add(port.name);
          }
        }

        const mapping = resolveQtDataType(port.typeId);
        if (!mapping) {
          portValid = false;
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.DATA_TYPE_UNSUPPORTED,
            `Unsupported Qt data port type '${port.typeId}' on node '${node.id}' port '${port.id}'`,
            portPath,
            portLoc,
          );
        }

        if (portValid && mapping) {
          if (port.direction === "in") dataInPorts.push({ port, mapping });
          else dataOutPorts.push({ port, mapping });
        }
      }

      // Match the concrete IDs and payloads of the new typed aliases. The
      // original two IDs are also valid in custom catalogs with other ports.
      if (node.typeId !== QT_NODE_TYPE_IDS.LogicModule && node.typeId !== QT_NODE_TYPE_IDS.UiPage) {
        const family = Object.values(QT_PIPELINES).find(f =>
          node.typeId === f.source || node.typeId === f.transform || node.typeId === f.page);
        if (family) {
          const matches = (ports: ResolvedDataPort[], suffix: string) => ports.length === 2
            && ports.some(p => p.port.id === "message" + suffix && p.mapping.qtType === "QString")
            && ports.some(p => p.port.id === family.port + suffix && p.mapping.qtType === family.type);
          const input = node.typeId === family.source ? !dataInPorts.length : matches(dataInPorts, "-in");
          const output = node.typeId === family.page ? !dataOutPorts.length : matches(dataOutPorts, "-out");
          if (!input || !output) {
            add(QT_ADAPTER_DIAGNOSTIC_CODES.DATA_TYPE_UNSUPPORTED,
              "Workflow ports must match the declared source, processor or page family", nodePath, nodeLoc);
          }
        }
      }

      const expectedControlIn = kind === "Start" ? 0 : 1;
      const expectedControlOut = kind === "End" ? 0 : 1;
      if (controlInPorts.length !== expectedControlIn || controlOutPorts.length !== expectedControlOut) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_PORT_CONTRACT,
          `Qt ${kind} node '${node.id}' must declare ${expectedControlIn} incoming and ${expectedControlOut} outgoing control port(s)`,
          nodePath,
          nodeLoc,
        );
      }

      const classified: ClassifiedNode = {
        node,
        kind,
        name,
        description,
        constraints,
        acceptanceCriteria,
        portById,
        rawDataInPorts,
        dataInPorts,
        dataOutPorts,
      };
      classifiedNodes.set(node.id, classified);
      if (kind === "Start") startNodes.push(classified);
      else if (kind === "End") endNodes.push(classified);
      else if (kind === "UiPage") uiPageNodes.push(classified);
    }

    if (startNodes.length !== 1) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.START_NODE_COUNT,
        `Qt linear runtime requires exactly one ${QT_NODE_TYPE_IDS.Start} node (found ${startNodes.length})`,
        "/nodes",
      );
    }
    if (endNodes.length !== 1) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.END_NODE_COUNT,
        `Qt linear runtime requires exactly one ${QT_NODE_TYPE_IDS.End} node (found ${endNodes.length})`,
        "/nodes",
      );
    }
    if (uiPageNodes.length > 1) {
      add(
        QT_ADAPTER_DIAGNOSTIC_CODES.UI_PAGE_COUNT,
        `Qt linear runtime allows at most one terminal ${QT_NODE_TYPE_IDS.UiPage} node (found ${uiPageNodes.length})`,
        "/nodes",
      );
    }

    const sortedEdges = [...unit.edges].sort((a, b) => compare(a.id, b.id));
    const controlOutgoing = new Map<string, UnitEdge[]>();
    const controlIncoming = new Map<string, UnitEdge[]>();
    const dataEdges: UnitEdge[] = [];

    for (const edge of sortedEdges) {
      const edgePath = `/edges/${edge.id}`;
      const edgeLoc: DiagnosticLocation = { edgeId: edge.id };

      if (isQtBlank(edge.id) || !isValidUtf16Text(edge.id)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.EDGE_ID_INVALID,
          "Qt linear runtime edge ID must be nonempty valid UTF-16 text",
          edgePath,
          edgeLoc,
        );
      }

      if (hasOwn(edge, "label")) {
        const label: unknown = Reflect.get(edge, "label");
        if (edge.kind !== "control") {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.EDGE_LABEL_UNSUPPORTED,
            `Qt linear runtime ${edge.kind} edge '${edge.id}' cannot carry a label field`,
            `${edgePath}/label`,
            edgeLoc,
          );
        } else if (label !== undefined && label !== "") {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.EDGE_LABEL_UNSUPPORTED,
            `Qt linear runtime edge '${edge.id}' must not carry a non-empty label`,
            `${edgePath}/label`,
            edgeLoc,
          );
        }
      }

      const allowedEdgeKeys = edge.kind === "control" ? ALLOWED_CONTROL_EDGE_KEYS : ALLOWED_DATA_EDGE_KEYS;
      for (const extraKey of findUnsupportedKeys(edge, allowedEdgeKeys)) {
        if (extraKey === "label") continue; // Already diagnosed as EDGE_LABEL_UNSUPPORTED above.
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
          `Qt widgets target does not support extra field '${extraKey}' on edge '${edge.id}'`,
          `${edgePath}/${extraKey}`,
          edgeLoc,
        );
      }

      for (const extraKey of findUnsupportedKeys(edge.source, ALLOWED_ENDPOINT_KEYS)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
          `Qt widgets target does not support extra field '${extraKey}' on edge '${edge.id}' source endpoint`,
          `${edgePath}/source/${extraKey}`,
          edgeLoc,
        );
      }

      for (const extraKey of findUnsupportedKeys(edge.target, ALLOWED_ENDPOINT_KEYS)) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.UNSUPPORTED_EXTRA_FIELD,
          `Qt widgets target does not support extra field '${extraKey}' on edge '${edge.id}' target endpoint`,
          `${edgePath}/target/${extraKey}`,
          edgeLoc,
        );
      }

      if (edge.kind === "event") {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.EVENT_UNSUPPORTED,
          `Qt linear runtime does not support event edge '${edge.id}'`,
          edgePath,
          edgeLoc,
        );
        continue;
      }

      const sourceNode = classifiedNodes.get(edge.source.nodeId);
      const targetNode = classifiedNodes.get(edge.target.nodeId);
      if (!sourceNode || !targetNode) {
        if (!allUnitNodeIds.has(edge.source.nodeId) || !allUnitNodeIds.has(edge.target.nodeId)) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.EDGE_ENDPOINT_INVALID,
            `Edge '${edge.id}' references a node outside projected unit '${unitId}'`,
            edgePath,
            edgeLoc,
          );
        }
        continue;
      }

      const sourcePort = sourceNode.portById.get(edge.source.portId);
      const targetPort = targetNode.portById.get(edge.target.portId);
      if (
        !sourcePort ||
        !targetPort ||
        sourcePort.direction !== "out" ||
        targetPort.direction !== "in" ||
        sourcePort.kind !== edge.kind ||
        targetPort.kind !== edge.kind
      ) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.EDGE_ENDPOINT_INVALID,
          `Edge '${edge.id}' endpoints do not match declared port direction or kind`,
          edgePath,
          edgeLoc,
        );
        continue;
      }

      if (edge.kind === "control") {
        if (sourcePort.typeId !== QT_CONTROL_FLOW_TYPE_ID || targetPort.typeId !== QT_CONTROL_FLOW_TYPE_ID) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_TYPE_UNSUPPORTED,
            `Control edge '${edge.id}' must connect exact '${QT_CONTROL_FLOW_TYPE_ID}' ports`,
            edgePath,
            edgeLoc,
          );
        }
        const outList = controlOutgoing.get(sourceNode.node.id) ?? [];
        outList.push(edge);
        controlOutgoing.set(sourceNode.node.id, outList);

        const inList = controlIncoming.get(targetNode.node.id) ?? [];
        inList.push(edge);
        controlIncoming.set(targetNode.node.id, inList);
      } else if (edge.kind === "data") {
        dataEdges.push(edge);
      }
    }

    let chainNodes: ClassifiedNode[] | undefined;
    let chainEdges: UnitEdge[] | undefined;

    if (startNodes.length === 1 && endNodes.length === 1 && classifiedNodes.size === sortedNodes.length) {
      let linearDegrees = true;
      for (const node of sortedNodes) {
        const info = classifiedNodes.get(node.id)!;
        const expectedIn = info.kind === "Start" ? 0 : 1;
        const expectedOut = info.kind === "End" ? 0 : 1;
        const actualIn = controlIncoming.get(node.id)?.length ?? 0;
        const actualOut = controlOutgoing.get(node.id)?.length ?? 0;
        if (actualIn !== expectedIn || actualOut !== expectedOut) {
          linearDegrees = false;
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_FLOW_NOT_LINEAR,
            `Qt linear runtime requires one connected chain without branching or merging (node '${node.id}' has ${actualIn} incoming and ${actualOut} outgoing control edges)`,
            `/nodes/${node.id}`,
            { nodeId: node.id },
          );
        }
      }

      const cycleNodeId = hasControlCycle(sortedNodes.map(n => n.id), controlOutgoing);
      if (cycleNodeId !== undefined) {
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_FLOW_CYCLE,
          `Qt linear runtime cannot contain control-flow cycles (cycle involves node '${cycleNodeId}')`,
          `/nodes/${cycleNodeId}`,
          { nodeId: cycleNodeId },
        );
      }

      // Check Start-reachability unconditionally (matching BlueprintValidator::validate) so
      // disconnected nodes are always reported even when their control degrees are also zero.
      const reachable = new Set<string>([startNodes[0].node.id]);
      const queue: string[] = [startNodes[0].node.id];
      for (let head = 0; head < queue.length; head++) {
        const currentId = queue[head];
        for (const outEdge of controlOutgoing.get(currentId) ?? []) {
          const nextId = outEdge.target.nodeId;
          if (!reachable.has(nextId)) {
            reachable.add(nextId);
            queue.push(nextId);
          }
        }
      }
      for (const node of sortedNodes) {
        if (!reachable.has(node.id)) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_FLOW_DISCONNECTED,
            `Node '${node.id}' does not belong to the Start-to-End linear chain`,
            `/nodes/${node.id}`,
            { nodeId: node.id },
          );
        }
      }

      for (const page of uiPageNodes) {
        const outList = controlOutgoing.get(page.node.id) ?? [];
        if (outList.some(outEdge => classifiedNodes.get(outEdge.target.nodeId)?.kind !== "End")) {
          add(
            QT_ADAPTER_DIAGNOSTIC_CODES.UI_PAGE_NOT_TERMINAL,
            `Qt UiPage '${page.node.id}' must be terminal, directly before End`,
            `/nodes/${page.node.id}`,
            { nodeId: page.node.id },
          );
        }
      }

      if (linearDegrees && cycleNodeId === undefined && reachable.size === sortedNodes.length) {
        const walkedNodes: ClassifiedNode[] = [];
        const walkedEdges: UnitEdge[] = [];
        const visited = new Set<string>();
        let cursor: ClassifiedNode | undefined = startNodes[0];

        while (cursor) {
          if (visited.has(cursor.node.id)) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.CONTROL_FLOW_CYCLE,
              `Qt linear runtime cannot contain control-flow cycles (node '${cursor.node.id}')`,
              `/nodes/${cursor.node.id}`,
              { nodeId: cursor.node.id },
            );
            break;
          }
          visited.add(cursor.node.id);
          walkedNodes.push(cursor);
          if (cursor.kind === "End") break;
          const outList = controlOutgoing.get(cursor.node.id) ?? [];
          if (outList.length !== 1) break;
          const nextEdge = outList[0];
          walkedEdges.push(nextEdge);
          cursor = classifiedNodes.get(nextEdge.target.nodeId);
        }

        if (visited.size === sortedNodes.length && walkedNodes.length >= 2 && walkedNodes[walkedNodes.length - 1].kind === "End") {
          chainNodes = walkedNodes;
          chainEdges = walkedEdges;
        }
      }
    }

    const predecessorByNodeId = new Map<string, string>();
    if (chainNodes) {
      for (let index = 1; index < chainNodes.length; index++) {
        predecessorByNodeId.set(chainNodes[index].node.id, chainNodes[index - 1].node.id);
      }
    }

    const incomingDataEdgesByTargetPort = new Map<string, UnitEdge[]>();
    const inputBindingByTargetPort = new Map<string, QtInputBindingIR>();

    for (const edge of dataEdges) {
      const sourceNode = classifiedNodes.get(edge.source.nodeId)!;
      const targetNode = classifiedNodes.get(edge.target.nodeId)!;
      const sourcePort = sourceNode.portById.get(edge.source.portId)!;
      const targetPort = targetNode.portById.get(edge.target.portId)!;
      const edgePath = `/edges/${edge.id}`;
      const edgeLoc: DiagnosticLocation = { edgeId: edge.id, nodeId: targetNode.node.id, portId: targetPort.id };

      const targetKey = tupleKey(targetNode.node.id, targetPort.id);
      const list = incomingDataEdgesByTargetPort.get(targetKey) ?? [];
      list.push(edge);
      incomingDataEdgesByTargetPort.set(targetKey, list);

      let edgeValid = true;
      if (chainNodes && predecessorByNodeId.get(targetNode.node.id) !== sourceNode.node.id) {
        edgeValid = false;
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.DATA_EDGE_NOT_DIRECT_PREDECESSOR,
          `Data edge '${edge.id}' must connect direct control predecessor to '${targetNode.node.id}'`,
          edgePath,
          edgeLoc,
        );
      }

      if (sourcePort.typeId !== targetPort.typeId) {
        edgeValid = false;
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.DATA_EDGE_TYPE_MISMATCH,
          `Data edge '${edge.id}' requires exact matching Qt type ('${sourcePort.typeId}' !== '${targetPort.typeId}') without coercion`,
          edgePath,
          edgeLoc,
        );
      }

      if (sourcePort.name !== targetPort.name) {
        edgeValid = false;
        add(
          QT_ADAPTER_DIAGNOSTIC_CODES.DATA_EDGE_RENAME_UNSUPPORTED,
          `Data edge '${edge.id}' cannot rename port '${sourcePort.name}' to '${targetPort.name}'`,
          edgePath,
          edgeLoc,
        );
      }

      const mapping = resolveQtDataType(targetPort.typeId);
      if (chainNodes && edgeValid && mapping && list.length === 1) {
        inputBindingByTargetPort.set(targetKey, {
          edgeId: edge.id,
          targetPortId: targetPort.id,
          sourceNodeId: sourceNode.node.id,
          sourcePortId: sourcePort.id,
          name: targetPort.name,
          sourceTypeId: mapping.typeId,
          qtType: mapping.qtType,
          qtMetaType: mapping.qtMetaType,
        });
      }
    }

    if (chainNodes) {
      for (const info of chainNodes) {
        if (info.kind !== "LogicModule" && info.kind !== "UiPage") continue;
        for (const inputPort of info.rawDataInPorts) {
          const targetKey = tupleKey(info.node.id, inputPort.id);
          const edges = incomingDataEdgesByTargetPort.get(targetKey) ?? [];
          const portPath = `/nodes/${info.node.id}/ports/${inputPort.id}`;
          const portLoc: DiagnosticLocation = { nodeId: info.node.id, portId: inputPort.id };

          if (edges.length === 0) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.DATA_INPUT_UNBOUND,
              `Input port '${inputPort.name}' on '${info.node.id}' must be bound by an explicit data edge from its direct predecessor`,
              portPath,
              portLoc,
            );
          } else if (edges.length > 1) {
            add(
              QT_ADAPTER_DIAGNOSTIC_CODES.DATA_INPUT_MULTIPLE_BINDINGS,
              `Input port '${inputPort.name}' on '${info.node.id}' cannot have multiple incoming data edges`,
              portPath,
              portLoc,
            );
          }
        }
      }
    }

    if (diagnostics.length > 0 || !chainNodes || !chainEdges) {
      return fail(diagnostics);
    }

    const entryNode = chainNodes[0];
    const exitNode = chainNodes[chainNodes.length - 1];
    const moduleNodes = chainNodes.slice(1, -1);
    const terminalPage = uiPageNodes.length === 1 ? uiPageNodes[0] : null;

    const toDataPortIR = ({ port, mapping }: ResolvedDataPort): QtDataPortIR => ({
      portId: port.id,
      name: port.name,
      sourceTypeId: mapping.typeId,
      qtType: mapping.qtType,
      qtMetaType: mapping.qtMetaType,
    });

    const executionSteps: QtExecutionStepIR[] = moduleNodes.map((info, order) => {
      const hash16 = moduleHash16(info.node.id);
      const inputs = info.dataInPorts.map(toDataPortIR).sort((a, b) => compare(a.name, b.name));
      const outputs = info.dataOutPorts.map(toDataPortIR).sort((a, b) => compare(a.name, b.name));
      const inputBindings = inputs
        .map(input => inputBindingByTargetPort.get(tupleKey(info.node.id, input.portId))!)
        .sort((a, b) => compare(a.name, b.name));
      const isUiPage = info.kind === "UiPage";
      return {
        order,
        nodeId: info.node.id,
        kind: isUiPage ? "UiPage" : "LogicModule",
        sourceTypeId: info.node.typeId as QtModuleTypeId,
        nodeDefinitionVersion: info.node.nodeDefinitionVersion,
        name: info.name,
        description: info.description,
        constraints: [...info.constraints],
        acceptanceCriteria: [...info.acceptanceCriteria],
        baseClass: isUiPage ? "QWidget" : "QObject",
        className: `Module_${hash16}`,
        factoryName: `createModule_${hash16}`,
        contractHeaderPath: `src/modules/${info.node.id}/contract.h`,
        inputs,
        outputs,
        inputBindings,
      };
    });

    const controlEdges: QtControlEdgeIR[] = chainEdges.map(edge => ({
      edgeId: edge.id,
      sourceNodeId: edge.source.nodeId,
      sourcePortId: edge.source.portId,
      targetNodeId: edge.target.nodeId,
      targetPortId: edge.target.portId,
      typeId: QT_CONTROL_FLOW_TYPE_ID,
    }));

    const targetIr: QtTargetIR = {
      targetId: QT_WIDGETS_TARGET_ID,
      targetIrVersion: QT_TARGET_IR_VERSION,
      unitId,
      sourceUnitIrSha256: unit.unitIrSha256,
      body: {
        runtimeModel: QT_RUNTIME_MODEL,
        framework: "Qt 6 Widgets",
        languageStandard: "C++17",
        buildSystem: "CMake",
        entryNodeId: entryNode.node.id,
        exitNodeId: exitNode.node.id,
        terminalPageNodeId: terminalPage ? terminalPage.node.id : null,
        hasUiPage: terminalPage !== null,
        controlChain: chainNodes.map(n => n.node.id),
        controlEdges,
        executionSteps,
      },
    };

    return deepFreeze({ ok: true as const, value: targetIr });
  }
}
