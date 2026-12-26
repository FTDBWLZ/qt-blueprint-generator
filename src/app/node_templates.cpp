#include "app/node_templates.h"
#include "app/blueprint_v2_canvas_helpers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryFile>

#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#endif

namespace {
constexpr int maxCommands = 64; // One ordered Reader preview, not a new protocol.
constexpr qint64 maxTemplateBytes = 512 * 1024;
constexpr qint64 maxLibraryBytes = 8 * 1024 * 1024;
constexpr int maxEntries = 128;

bool fail(QString &error, const QString &reason)
{
    error = reason;
    return false;
}

bool text(const QJsonValue &v, qsizetype maxLength = 256)
{
    const auto value = v.toString();
    return !value.trimmed().isEmpty() && value.size() <= maxLength
        && std::none_of(value.cbegin(), value.cend(), [](QChar c) {
            return c.category() == QChar::Other_Control || c == QChar::LineSeparator || c == QChar::ParagraphSeparator;
        });
}

bool keys(const QJsonObject &object, std::initializer_list<const char *> fields)
{
    return object.size() == qsizetype(fields.size())
        && std::all_of(fields.begin(), fields.end(), [&](const char *key) { return object.contains(key); });
}

bool scalar(const QJsonValue &v)
{
    if (v.isString()) return v.toString().size() <= 16384 && !v.toString().contains(QChar::Null);
    return v.isBool() || v.isNull() || (v.isDouble() && std::abs(v.toDouble()) <= 9007199254740991.);
}

bool validNode(const QJsonObject &node)
{
    if (!keys(node, {"id", "typeId", "nodeDefinitionVersion", "properties", "parameters", "portNames", "x", "y"})
        || !text(node["id"]) || !text(node["typeId"]) || !text(node["nodeDefinitionVersion"])
        || !node["properties"].isObject() || !node["parameters"].isArray() || !node["portNames"].isObject())
        return false;
    for (const auto axis : {"x", "y"})
        if (!node[axis].isDouble() || std::abs(node[axis].toDouble()) > 500000.) return false;
    const auto props = node["properties"].toObject();
    if (props.size() > 64) return false;
    for (auto it = props.begin(); it != props.end(); ++it)
        if (it.key() == "__proto__" || !text(it.key()) || !scalar(it.value())) return false;
    QSet<QString> seen;
    for (const auto &value : node["parameters"].toArray()) {
        const auto key = value.toString();
        if (!props.contains(key) || props[key].isNull() || seen.contains(key)) return false;
        seen.insert(key);
    }
    const auto names = node["portNames"].toObject();
    for (auto it = names.begin(); it != names.end(); ++it)
        if (!text(it.key()) || !text(it.value())) return false;
    return true;
}

QJsonObject one(const QJsonArray &values, const QString &field, const QJsonValue &key)
{
    QJsonObject result;
    for (const auto &v : values) {
        const auto obj = v.toObject();
        if (obj[field] != key) continue;
        if (!result.isEmpty()) return {};
        result = obj;
    }
    return result;
}

struct Catalog {
    QJsonObject unit;
    QMap<QString, QJsonObject> declarations;
    QJsonArray dependencies;
};

// Only use local, trusted definitions. Never accept new descriptors or change
// the target project's locks based on an imported document.
Catalog lookup(const NodeTemplates::Context &context, const QJsonArray &nodes, QString &error)
{
    const auto document = context.readResult["document"].toObject();
    const auto units = document["units"].toArray();
    const auto unit = units.isEmpty() ? QJsonObject{} : units.first().toObject();
    if (units.size() != 1 || !text(unit["id"]) || !text(unit["targetId"]) || !text(unit["pluginId"])) {
        error = NodeTemplates::tr("Open a project with one editable unit to use templates.");
        return {};
    }
    Catalog result{unit, {}, {}};
    QMap<QString, QJsonObject> manifests;
    QMap<QString, QString> providers;
    QSet<QString> needed{unit["pluginId"].toString()};
    for (const auto &descriptor : context.registry["descriptors"].toArray()) {
        const auto plugin = descriptor.toObject();
        const auto manifest = plugin["manifest"].toObject();
        const auto provider = manifest["pluginId"].toString();
        manifests.insert(provider, manifest);
        if (manifest["targets"].toArray().contains(unit["targetId"])) needed.insert(provider);
        for (const auto &item : plugin["nodeDefinitions"].toArray()) {
            const auto declaration = item.toObject();
            const auto type = declaration["typeId"].toString();
            result.declarations.insert(type, declaration);
            providers.insert(type, provider);
        }
    }
    for (const auto &item : nodes) {
        const auto node = item.toObject();
        const auto type = node["typeId"].toString();
        const auto definition = result.declarations.value(type);
        if (!context.catalog.contains(type) || definition["portMode"] != "static"
            || !definition["supportedTargets"].toArray().contains(unit["targetId"])) {
            error = NodeTemplates::tr("The current node library does not provide %1 for this target.").arg(type);
            return {};
        }
        if (node["nodeDefinitionVersion"] != definition["nodeDefinitionVersion"]) {
            error = NodeTemplates::tr("%1 requires definition %2. This project provides %3.")
                        .arg(type, node["nodeDefinitionVersion"].toString(), definition["nodeDefinitionVersion"].toString());
            return {};
        }
        needed.insert(providers.value(type));
    }

    auto pending = needed.values();
    QMap<QString, QJsonObject> locks;
    while (!pending.isEmpty()) {
        const auto id = pending.takeLast();
        if (locks.contains(id)) continue;
        const auto trusted = one(context.registry["trustedLocks"].toArray(), "pluginId", id);
        if (!manifests.contains(id) || trusted.isEmpty()
            || one(document["pluginLocks"].toArray(), "pluginId", id) != trusted) {
            error = NodeTemplates::tr("Missing or untrusted project dependency %1. Check the project's node library.").arg(id);
            return {};
        }
        locks.insert(id, trusted);
        for (const auto &dependency : manifests[id]["dependencies"].toArray())
            pending.append(dependency.toObject()["pluginId"].toString());
    }
    for (const auto &lock : std::as_const(locks)) result.dependencies.append(lock);
    return result;
}

QJsonObject endpoint(const QJsonObject &ep, const QMap<QString, QString> &ids)
{
    return {{"nodeId", ids.value(ep["nodeId"].toString())}, {"portId", ep["portId"]}};
}
} // namespace

bool NodeTemplates::validate(const QJsonObject &entry, QString &error)
{
    error.clear();
    if (entry["format"] != "blueprint-node-template" || entry["schemaVersion"] != 1)
        return fail(error, tr("Unsupported template format or schema version."));
    const auto invalid = [&] { return fail(error, tr("Invalid template data. Check its nodes, parameters and internal connections.")); };
    if (!keys(entry, {"format", "schemaVersion", "name", "category", "description", "version", "targetId",
                      "dependencies", "nodes", "edges", "reconnect"})
        || !text(entry["name"], 96) || !text(entry["category"], 60) || !text(entry["version"], 32)
        || !entry["description"].isString() || entry["description"].toString().size() > 1000
        || !text(entry["targetId"]) || !entry["dependencies"].isArray() || !entry["nodes"].isArray()
        || !entry["edges"].isArray() || !entry["reconnect"].isArray()) return invalid();

    QSet<QString> plugins;
    for (const auto &lock : entry["dependencies"].toArray()) {
        const auto dependency = lock.toObject();
        if (!keys(dependency, {"pluginId", "version", "package", "pluginApiVersion", "sha256"})) return invalid();
        for (const auto &v : dependency)
            if (!text(v)) return invalid();
        const auto id = dependency["pluginId"].toString();
        if (plugins.contains(id)) return invalid();
        plugins.insert(id);
    }
    if (plugins.isEmpty()) return invalid();

    QSet<QString> ids;
    qsizetype commands = entry["edges"].toArray().size();
    qsizetype properties = 0;
    for (const auto &item : entry["nodes"].toArray()) {
        const auto node = item.toObject();
        const auto id = node["id"].toString();
        if (!validNode(node) || ids.contains(id)) return invalid();
        properties += node["properties"].toObject().size();
        commands += 1 + node["portNames"].toObject().size();
        ids.insert(id);
    }
    if (ids.isEmpty() || properties > 256) return invalid();
    if (commands > maxCommands || entry["reconnect"].toArray().size() > 256)
        return fail(error, tr("Choose a smaller selection. A template supports %1 node, connection and port edits.").arg(maxCommands));

    const auto validEndpoint = [&](const QJsonObject &ep) {
        return ids.contains(ep["nodeId"].toString()) && text(ep["portId"]);
    };
    for (const auto &item : entry["edges"].toArray()) {
        const auto edge = item.toObject();
        if (!keys(edge, {"from", "to"})) return invalid();
        for (const auto key : {"from", "to"}) {
            const auto ep = edge[key].toObject();
            if (!keys(ep, {"nodeId", "portId"}) || !validEndpoint(ep)) return invalid();
        }
    }
    for (const auto &item : entry["reconnect"].toArray()) {
        const auto ep = item.toObject();
        if (!keys(ep, {"nodeId", "portId", "direction"}) || !validEndpoint(ep)
            || (ep["direction"] != "in" && ep["direction"] != "out")) return invalid();
    }
    if (QJsonDocument(entry).toJson(QJsonDocument::Compact).size() > maxTemplateBytes)
        return fail(error, tr("This template exceeds 512 KiB. Choose fewer nodes."));
    return true;
}

QJsonObject NodeTemplates::capture(const Context &context, const QVector<int> &selection,
                                   const QHash<QString, QPointF> &positions, QString &error)
{
    error.clear();
    if (selection.isEmpty()) {
        error = tr("Select one or more nodes on the canvas first.");
        return {};
    }
    if (selection.size() > maxCommands) {
        error = tr("Choose a smaller selection. A template supports %1 node, connection and port edits.").arg(maxCommands);
        return {};
    }
    const auto doc = context.readResult["document"].toObject();
    const auto original = doc["nodes"].toArray();
    const auto view = context.readResult["nodes"].toArray();
    auto ordered = selection;
    std::sort(ordered.begin(), ordered.end());
    QMap<QString, QString> ids;
    QJsonArray chosen;
    for (const int i : std::as_const(ordered)) {
        const auto node = original.at(i).toObject();
        const auto id = node["id"].toString();
        if (view.at(i).toObject()["kind"] != "known" || id.isEmpty() || ids.contains(id)
            || one(original, "id", id).isEmpty()) {
            error = tr("Only known nodes with unique IDs can be saved.");
            return {};
        }
        ids.insert(id, QStringLiteral("n%1").arg(chosen.size() + 1));
        chosen.append(node);
    }
    const auto catalog = lookup(context, chosen, error);
    if (!error.isEmpty()) return {};
    if (!doc["driverBindings"].toArray().isEmpty()) {
        error = tr("Driver bindings cannot be included in a node template.");
        return {};
    }

    const auto first = chosen.first().toObject();
    const auto origin = positions.value(first["id"].toString());
    QJsonArray nodes;
    for (const auto &item : std::as_const(chosen)) {
        const auto source = item.toObject();
        const auto id = source["id"].toString();
        const auto type = source["typeId"].toString();
        const auto definition = catalog.declarations.value(type);
        const auto properties = source["properties"].toObject();
        const auto declared = definition["propertiesSchema"].toObject()["properties"].toObject();
        QJsonArray parameters;
        for (auto it = properties.begin(); it != properties.end(); ++it) {
            if (!scalar(it.value())) {
                error = tr("Template properties must be text, numbers, switches or null. Check %1.").arg(it.key());
                return {};
            }
            if (declared.contains(it.key()) && !it.value().isNull()) parameters.append(it.key());
        }
        QJsonObject portNames;
        const auto ports = source["ports"].toArray();
        const auto schema = definition["ports"].toArray();
        if (source["unitId"] != catalog.unit["id"] || !source["properties"].isObject()
            || ports.size() != schema.size() || source.contains("extensions")) {
            error = tr("Node %1 contains data that cannot be reproduced by the current library.").arg(id);
            return {};
        }
        for (const auto &port : ports) {
            const auto data = port.toObject();
            const auto trusted = one(schema, "id", data["id"]);
            if (trusted.isEmpty() || one(ports, "id", data["id"]).isEmpty()
                || trusted["direction"] != data["direction"] || trusted["kind"] != data["kind"]
                || trusted["typeId"] != data["typeId"] || data.contains("extensions")) {
                error = tr("Port %1 does not match its trusted definition.").arg(data["id"].toString());
                return {};
            }
            if (trusted["name"] != data["name"]) portNames[data["id"].toString()] = data["name"];
        }
        const auto offset = positions.value(id, origin + QPointF(360 * nodes.size(), 0)) - origin;
        nodes.append(QJsonObject{{"id", ids.value(id)}, {"typeId", type},
                                 {"nodeDefinitionVersion", source["nodeDefinitionVersion"]},
                                 {"properties", properties}, {"parameters", parameters}, {"portNames", portNames},
                                 {"x", offset.x()}, {"y", offset.y()}});
    }

    QJsonArray edges, reconnect;
    for (const auto &group : {"edges", "channels"}) {
        for (const auto &item : doc[group].toArray()) {
            const auto edge = item.toObject();
            const auto from = edge["source"].toObject();
            const auto to = edge["target"].toObject();
            const bool insideFrom = ids.contains(from["nodeId"].toString());
            const bool insideTo = ids.contains(to["nodeId"].toString());
            if (!insideFrom && !insideTo) continue;
            if (group == QLatin1String("channels") || edge.contains("extensions")) {
                error = tr("Channels and extended connections cannot be saved in this template.");
                return {};
            }
            if (insideFrom && insideTo) {
                edges.append(QJsonObject{{"from", endpoint(from, ids)}, {"to", endpoint(to, ids)}});
            } else {
                // Do not store or later reconnect to a foreign node by name.
                auto local = endpoint(insideFrom ? from : to, ids);
                local["direction"] = insideFrom ? "out" : "in";
                reconnect.append(local);
            }
        }
    }
    auto name = first["properties"].toObject()["name"].toString().simplified().left(72);
    if (name.isEmpty()) name = tr("New template");
    if (nodes.size() > 1) name = tr("%1 and %2 more").arg(name, QString::number(nodes.size() - 1));
    const QJsonObject entry{{"format", "blueprint-node-template"}, {"schemaVersion", 1},
                            {"name", name}, {"category", tr("My nodes")}, {"version", "1.0.0"}, {"description", ""},
                            {"targetId", catalog.unit["targetId"]}, {"dependencies", catalog.dependencies},
                            {"nodes", nodes}, {"edges", edges}, {"reconnect", reconnect}};
    return prepare(context, entry, error).edits.isEmpty() ? QJsonObject{} : entry;
}

NodeTemplates::Plan NodeTemplates::prepare(const Context &context, const QJsonObject &entry, QString &error)
{
    if (!validate(entry, error)) return {};
    const auto nodes = entry["nodes"].toArray();
    const auto catalog = lookup(context, nodes, error);
    if (!error.isEmpty()) return {};
    if (entry["targetId"] != catalog.unit["targetId"]) {
        error = tr("This template requires target %1.").arg(entry["targetId"].toString());
        return {};
    }
    const auto locks = entry["dependencies"].toArray();
    for (const auto &item : locks) {
        const auto lock = item.toObject();
        if (one(catalog.dependencies, "pluginId", lock["pluginId"]) != lock) {
            error = tr("Incompatible library. This template requires %1 %2 with the original package digest.")
                        .arg(lock["pluginId"].toString(), lock["version"].toString());
            return {};
        }
    }
    if (locks.size() != catalog.dependencies.size()) {
        error = tr("The template does not declare all required dependencies.");
        return {};
    }

    using namespace BlueprintV2CanvasHelpers;
    Plan result;
    auto nodeIds = collectExistingNodeIds(context.readResult);
    nodeIds.unite(context.layoutNodeIds);
    auto edgeIds = collectExistingEdgeIds(context.readResult);
    const auto doc = context.readResult["document"].toObject();
    // A reference to a deleted or missing node still reserves its ID. Reusing it
    // would silently connect an existing edge or channel to an inserted copy.
    for (const auto group : {"edges", "channels"}) {
        for (const auto &item : doc[group].toArray()) {
            const auto edge = item.toObject();
            for (const auto end : {"source", "target"})
                nodeIds.insert(edge[end].toObject()["nodeId"].toString());
        }
    }
    // Generated files share a case-insensitive namespace on Windows.
    for (const auto &id : nodeIds.values()) nodeIds.insert(id.toCaseFolded());
    for (const auto &id : edgeIds.values()) edgeIds.insert(id.toCaseFolded());
    qsizetype sourceIndex = doc["nodes"].toArray().size();
    QMap<QString, QString> ids;
    QMap<QString, QJsonArray> ports;
    for (const auto &item : nodes) {
        const auto node = item.toObject();
        const auto key = node["id"].toString();
        const auto type = node["typeId"].toString();
        const auto id = generateNextNodeId(type, nodeIds);
        const auto definition = catalog.declarations.value(type);
        const auto schema = definition["propertiesSchema"].toObject()["properties"].toObject();
        for (const auto &param : node["parameters"].toArray()) {
            if (!schema.contains(param.toString())) {
                error = tr("Parameter %1 is not declared by %2.").arg(param.toString(), type);
                return {};
            }
        }
        nodeIds.insert(id);
        ids.insert(key, id);
        ports.insert(key, definition["ports"].toArray());
        result.offsets.insert(id, {node["x"].toDouble(), node["y"].toDouble()});
        result.edits.append(makeAddNodeEdit(id, type, catalog.unit["id"].toString(), node["properties"].toObject()));
        auto names = node["portNames"].toObject();
        for (int p = 0; p < ports[key].size(); ++p) {
            const auto portId = ports[key].at(p).toObject()["id"].toString();
            if (!names.contains(portId)) continue;
            result.edits.append(QJsonObject{{"kind", "port-name"}, {"sourceIndex", sourceIndex},
                                            {"portIndex", p}, {"portId", portId}, {"value", names.take(portId)}});
        }
        if (!names.isEmpty()) {
            error = tr("Port %1 does not match its trusted definition.").arg(names.keys().first());
            return {};
        }
        ++sourceIndex;
    }
    const auto hasPort = [&](const QJsonObject &ep, const QString &direction) {
        const auto port = one(ports.value(ep["nodeId"].toString()), "id", ep["portId"]);
        if (port["direction"] == direction) return true;
        return fail(error, tr("Port %1 does not match its trusted definition.").arg(ep["portId"].toString()));
    };
    for (const auto &item : entry["reconnect"].toArray()) {
        const auto ep = item.toObject();
        if (!hasPort(ep, ep["direction"].toString())) return {};
    }
    for (const auto &value : entry["edges"].toArray()) {
        const auto edge = value.toObject();
        const auto from = edge["from"].toObject();
        const auto to = edge["to"].toObject();
        if (!hasPort(from, "out") || !hasPort(to, "in")) return {};
        const auto id = generateNextEdgeId(edgeIds);
        edgeIds.insert(id);
        result.edits.append(makeAddEdgeEdit(id, ids.value(from["nodeId"].toString()), from["portId"].toString(),
                                             ids.value(to["nodeId"].toString()), to["portId"].toString()));
    }
    return result;
}

namespace {
// Reject redirected storage and shared file identities. Local library writes
// use a cooperating lock and a byte-for-byte baseline, like the layout store.
bool regularPath(const QString &path)
{
    // Cleaning link/../file before checking the path would skip the link.
    const auto portablePath = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(path) || portablePath.split('/').contains("..")) return false;
    for (QString current = QDir::cleanPath(portablePath);;) {
        const QFileInfo file(current);
        if (file.isSymLink() || file.isJunction()) return false;
#ifdef Q_OS_WIN
        const auto native = QDir::toNativeSeparators(current);
        const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
        const auto parent = file.absolutePath();
        if (parent == current) return true;
        current = parent;
    }
}

bool singleLink(QFile &file)
{
#ifdef Q_OS_WIN
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(file.handle())), &info)
        && info.nNumberOfLinks == 1 && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat info {};
    return fstat(file.handle(), &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1;
#endif
}

bool readFile(const QString &path, QByteArray &data, qint64 limit, bool allowMissing)
{
    if (!regularPath(path)) return false;
    const QFileInfo info(path);
    if (!info.exists() && allowMissing) {
        data.clear();
        return true;
    }
    QFile input(path);
    if (!info.isFile() || !input.open(QIODevice::ReadOnly) || !singleLink(input)
        || input.size() < 1 || input.size() > limit) return false;
    data = input.read(limit + 1);
    return input.error() == QFileDevice::NoError && data.size() <= limit && input.atEnd() && !data.isEmpty();
}

QStringList identity(const QJsonObject &entry)
{
    QStringList key;
    for (const auto field : {"category", "name", "version"})
        key << entry[field].toString().simplified().normalized(QString::NormalizationForm_C).toCaseFolded();
    return key;
}
} // namespace

NodeTemplateLibrary::NodeTemplateLibrary(const QString &directory) : m_directory(directory)
{
    if (!m_directory.isEmpty()) return;
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!base.isEmpty()) m_directory = QDir(base).filePath("blueprint-v2-templates");
}

bool NodeTemplateLibrary::open(QString &error)
{
    error.clear();
    m_open = false;
    m_entries = {};
    const auto path = QDir(m_directory).filePath("library.json");
    if (!regularPath(m_directory) || !readFile(path, m_baseline, maxLibraryBytes, true))
        return fail(error, tr("Cannot read the local template library. Check file size, permissions and links."));
    if (!m_baseline.isEmpty()) {
        const auto root = QJsonDocument::fromJson(m_baseline).object();
        const auto entries = root["templates"].toArray();
        if (!keys(root, {"schemaVersion", "templates"}) || root["schemaVersion"] != 1
            || !root["templates"].isArray() || entries.size() > maxEntries)
            return fail(error, tr("Invalid local library. Its contents have been left unchanged."));
        QSet<QStringList> seen;
        for (const auto &item : entries) {
            const auto entry = item.toObject();
            if (!NodeTemplates::validate(entry, error)) return false;
            if (seen.contains(identity(entry)))
                return fail(error, tr("Invalid local library. Its contents have been left unchanged."));
            seen.insert(identity(entry));
        }
        m_entries = entries;
    }
    m_open = true;
    return true;
}

bool NodeTemplateLibrary::commit(const QJsonArray &next, QString &error)
{
    error.clear();
    if (!m_open || !regularPath(m_directory) || !QDir().mkpath(m_directory))
        return fail(error, tr("Cannot open the local template directory."));
    const auto bytes = QJsonDocument(QJsonObject{{"schemaVersion", 1}, {"templates", next}})
                           .toJson(QJsonDocument::Compact);
    if (next.size() > maxEntries || bytes.size() > maxLibraryBytes)
        return fail(error, tr("The library is full (128 templates or 8 MiB). Export and remove unused versions."));
    const auto path = QDir(m_directory).filePath("library.json");
    QLockFile lock(path + ".lock");
    if (!regularPath(path + ".lock") || !lock.tryLock())
        return fail(error, tr("Another editor is using the template library. Try again."));
    QByteArray current;
    if (!readFile(path, current, maxLibraryBytes, true) || current != m_baseline)
        return fail(error, tr("The library changed on disk. Reopen it before saving."));
    QSaveFile output(path);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size()
        || !readFile(path, current, maxLibraryBytes, true) || current != m_baseline || !output.commit())
        return fail(error, tr("Could not save the library. Reopen it and check the current contents."));
    m_baseline = bytes;
    m_entries = next;
    return true;
}

bool NodeTemplateLibrary::add(const QJsonObject &entry, QString &error)
{
    if (!NodeTemplates::validate(entry, error)) return false;
    for (const auto &item : std::as_const(m_entries))
        if (identity(item.toObject()) == identity(entry))
            return fail(error, tr("That category, name and version already exist. Use a new version."));
    auto next = m_entries;
    next.append(entry);
    return commit(next, error);
}

bool NodeTemplateLibrary::remove(int index, QString &error)
{
    if (index < 0 || index >= m_entries.size()) return fail(error, tr("Choose a template version."));
    auto next = m_entries;
    next.removeAt(index);
    return commit(next, error);
}

QJsonObject NodeTemplateLibrary::readTemplate(const QString &file, QString &error)
{
    QByteArray bytes;
    if (!readFile(file, bytes, maxTemplateBytes, false)) {
        error = tr("Choose a regular template file of 512 KiB or less, without links.");
        return {};
    }
    const auto entry = QJsonDocument::fromJson(bytes).object();
    return NodeTemplates::validate(entry, error) ? entry : QJsonObject{};
}

bool NodeTemplateLibrary::exportTemplate(const QJsonObject &entry, const QString &file, QString &error)
{
    if (!NodeTemplates::validate(entry, error)) return false;
    const QFileInfo destination(file);
    if (!file.endsWith(".bpt.json", Qt::CaseInsensitive) || destination.exists() || !regularPath(file)
        || destination.fileName().contains(':'))
        return fail(error, tr("Choose a new .bpt.json file. Existing files will not be overwritten."));
    const auto bytes = QJsonDocument(entry).toJson(QJsonDocument::Compact);
    QTemporaryFile output(destination.absolutePath() + "/.template-XXXXXX");
    if (!output.open() || output.write(bytes) != bytes.size() || !output.flush() || !regularPath(file)
        || !output.rename(file))
        return fail(error, tr("Could not export the template. Check the destination folder."));
    output.setAutoRemove(false);
    return true;
}
