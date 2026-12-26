// One request, one reply. Only the document and project handlers perform file operations.
import { handleReaderRequest, MESSAGE_LIMIT, type ReaderReply } from "./blueprint-reader-protocol.js";
import { handleBlueprintDocumentRequest, type BlueprintDocumentReply } from "./blueprint-document-protocol.js";
import { handleBlueprintProjectRequest, type BlueprintProjectReply } from "./blueprint-project.js";
import { handleCompileRequest, type CompileReply } from "./blueprint-compile.js";
import { handleSuggestionRequest, type SuggestionReply } from "./blueprint-suggestions.js";
const error = (code: string): ReaderReply => ({ protocolVersion: 1, requestId: "", canGenerate: false, status: "error", diagnostics: [{ code, severity: "error", message: code, path: "/request" }] });
const writeOperations = new Set(["save", "create", "save-as"]);
type Reply = ReaderReply | BlueprintDocumentReply | BlueprintProjectReply | CompileReply | SuggestionReply;

// Preserve the in-process Store/Editor DTOs. Only the wire representation uses
// a fixed reference, and only for the exact snapshot shared by both fields.
function wireReply(value: Reply) {
  if (value.protocolVersion !== 2 || !("readResult" in value.result) || !value.result.readResult ||
      !("readResult" in value) || value.result.readResult !== value.readResult) return value;
  const { readResult, ...result } = value.result;
  return { ...value, result: { ...result, readResultRef: "/readResult" as const } };
}

function encodingFailure(value: Reply, code: "REPLY_SERIALIZATION_FAILED" | "REPLY_TOO_LARGE") {
  if (value.protocolVersion === 1) return { ...error(code), requestId: value.requestId };
  const uncertain = writeOperations.has(value.operation) &&
    !("writeState" in value.result && value.result.writeState === "not-written");
  const reason = (value.operation === "load" ? "Load reply" : "Reader reply") +
    (code === "REPLY_TOO_LARGE" ? " exceeds 32 MiB." : " could not be serialized.");
  const message = reason + (uncertain ? " Inspect and reload the destination before saving again." :
    code === "REPLY_TOO_LARGE" ? " Reduce large fields and retry." : " Reduce nested data and retry.");
  return {
    protocolVersion: 2, requestId: value.requestId, operation: value.operation.slice(0, 256), canGenerate: false,
    result: { status: "failed", code, message, canGenerate: false, writeState: uncertain ? "committed-unverified" : "not-written" },
  };
}

function encode(value: unknown): string | undefined {
  // QJsonDocument also has a nesting limit, even when V8 can encode the tree.
  const ancestors: object[] = [];
  const output = JSON.stringify(value, function (this: object, _key, child) {
    if (child !== null && typeof child === "object") {
      while (ancestors.length && ancestors.at(-1) !== this) ancestors.pop();
      if (ancestors.length >= 1024) throw new RangeError("Reply nesting exceeds 1024 containers");
      ancestors.push(child);
    }
    return child;
  });
  // The newline is part of the byte budget enforced by the Qt process.
  return Buffer.byteLength(output) + 1 <= MESSAGE_LIMIT ? output : undefined;
}

let size = 0;
const chunks: Buffer[] = [];
let replied = false;
function reply(value: Reply, compact = false) {
  if (replied) return;
  let output: string | undefined;
  try {
    const projected = wireReply(value);
    // Older clients expect two matching snapshots. Keep that shape when it fits.
    output = encode(compact ? projected : value);
    if (output === undefined && !compact && projected !== value) output = encode(projected);
  } catch {
    output = JSON.stringify(encodingFailure(value, "REPLY_SERIALIZATION_FAILED"));
  }
  output ??= JSON.stringify(encodingFailure(value, "REPLY_TOO_LARGE"));
  replied = true;
  process.stdout.write(output + "\n");
}
process.stdin.on("data", (chunk: Buffer) => {
  size += chunk.length;
  if (size > MESSAGE_LIMIT) {
    reply(error("REQUEST_TOO_LARGE"));
    process.stdin.destroy();
  } else chunks.push(chunk);
});
process.stdin.on("end", async () => {
  if (replied) return;
  try {
    const text = new TextDecoder("utf-8", { fatal: true }).decode(Buffer.concat(chunks));
    const input=JSON.parse(text);
    const compact = input?.protocolVersion === 2 && input.readResultRef === "/readResult";
    if (input && typeof input === "object" && !Array.isArray(input) && input.protocolVersion === 2 && input.operation === "compile") {
      reply(handleCompileRequest(input));
    } else if (input?.protocolVersion === 2 && input.operation === "suggest") {
      reply(await handleSuggestionRequest(input));
    } else if (input && typeof input === "object" && !Array.isArray(input) && input.protocolVersion === 2 &&
        ["catalog", "create", "save-as"].includes(input.operation)) {
      reply(await handleBlueprintProjectRequest(input), compact);
    } else {
      reply(input?.protocolVersion===2 ? await handleBlueprintDocumentRequest(input) : handleReaderRequest(input), compact);
    }
  } catch { reply(error("REQUEST_INVALID")); }
});
process.stdin.on("error", () => reply(error("STDIN_ERROR")));
