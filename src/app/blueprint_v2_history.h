#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <cmath>
#include <limits>

// P2D — Blueprint v2 grouped-transaction undo/redo history and ordered edit-batch helpers.
//
// Each entry stores a validated protocolVersion 2 lossless reply and the exact edit batch from
// the current disk baseline that produced it. Undo/redo navigates within the unsaved draft
// session using those cached lossless replies and original edit batches (never reconstructing
// topology on the Qt side). Verified Save / Save As resets the history as a clean checkpoint.
// Both entry count and total cached source bytes are bounded.
class BlueprintV2History final
{
public:
    static constexpr int MaxEntries = 64;
    static constexpr qsizetype MaxCachedBytes = 32 * 1024 * 1024;

    struct Snapshot {
        QJsonObject acceptedReply;
        QJsonArray editsFromBaseline;
    };

    static bool isTopologyEdit(const QJsonObject &edit)
    {
        const QString kind = edit.value(QStringLiteral("kind")).toString();
        return kind == QLatin1String("add-node")
            || kind == QLatin1String("remove-node")
            || kind == QLatin1String("add-edge")
            || kind == QLatin1String("remove-edge")
            || kind == QLatin1String("remove-selection");
    }

    static qsizetype lastTopologyIndex(const QJsonArray &edits)
    {
        for (qsizetype i = edits.size() - 1; i >= 0; --i) {
            if (isTopologyEdit(edits.at(i).toObject()))
                return i;
        }
        return -1;
    }

    static QString scalarEditKey(QJsonObject edit)
    {
        edit.remove(QStringLiteral("value"));
        edit.remove(QStringLiteral("valueLiteral"));
        return QString::fromUtf8(QJsonDocument(edit).toJson(QJsonDocument::Compact));
    }

    static bool sameJsonScalarLiteral(const QString &left, const QString &right)
    {
        QJsonParseError errLeft;
        QJsonParseError errRight;
        const QJsonDocument docLeft = QJsonDocument::fromJson((QStringLiteral("[") + left + QStringLiteral("]")).toUtf8(), &errLeft);
        const QJsonDocument docRight = QJsonDocument::fromJson((QStringLiteral("[") + right + QStringLiteral("]")).toUtf8(), &errRight);
        if (errLeft.error != QJsonParseError::NoError || errRight.error != QJsonParseError::NoError
            || docLeft.array().size() != 1 || docRight.array().size() != 1) {
            return false;
        }
        const QJsonValue a = docLeft.array().at(0);
        const QJsonValue b = docRight.array().at(0);
        if (a.isDouble() && b.isDouble() && a.toDouble() == 0.0 && b.toDouble() == 0.0) {
            return left.trimmed().startsWith(QLatin1Char('-')) == right.trimmed().startsWith(QLatin1Char('-'));
        }
        return a == b;
    }

    static bool validNonNegativeIndex(const QJsonValue &value, int &out) {
        if (!value.isDouble()) return false;
        const double number = value.toDouble();
        if (!std::isfinite(number) || std::floor(number) != number
            || number < 0.0 || number > static_cast<double>(std::numeric_limits<int>::max())) {
            return false;
        }
        out = static_cast<int>(number);
        return true;
    }

    static bool matchesBaselineScalar(const QJsonObject &edit, const QJsonObject &baselineTargets)
    {
        if (baselineTargets.isEmpty())
            return false;
        const QString kind = edit.value(QStringLiteral("kind")).toString();
        if (kind == QLatin1String("project-name")) {
            return edit.value(QStringLiteral("value")).toString()
                == baselineTargets.value(QStringLiteral("projectName")).toString();
        }
        if (kind == QLatin1String("node-property") || kind == QLatin1String("port-name")) {
            int sourceIndex;
            if (!validNonNegativeIndex(edit.value(QStringLiteral("sourceIndex")), sourceIndex))
                return false;
            for (const QJsonValue &nodeVal : baselineTargets.value(QStringLiteral("nodes")).toArray()) {
                const QJsonObject node = nodeVal.toObject();
                if (node.value(QStringLiteral("sourceIndex")) != sourceIndex)
                    continue;
                if (kind == QLatin1String("node-property")) {
                    const QString propName = edit.value(QStringLiteral("property")).toString();
                    for (const QJsonValue &propVal : node.value(QStringLiteral("properties")).toArray()) {
                        const QJsonObject prop = propVal.toObject();
                        if (prop.value(QStringLiteral("property")).toString() == propName) {
                            return sameJsonScalarLiteral(
                                edit.value(QStringLiteral("valueLiteral")).toString(),
                                prop.value(QStringLiteral("valueLiteral")).toString());
                        }
                    }
                    return false;
                }
                int portIndex;
                if (!validNonNegativeIndex(edit.value(QStringLiteral("portIndex")), portIndex))
                    return false;
                const QString portId = edit.value(QStringLiteral("portId")).toString();
                for (const QJsonValue &portVal : node.value(QStringLiteral("ports")).toArray()) {
                    const QJsonObject port = portVal.toObject();
                    if (port.value(QStringLiteral("portIndex")) == portIndex
                        && port.value(QStringLiteral("portId")).toString() == portId) {
                        return edit.value(QStringLiteral("value")).toString()
                            == port.value(QStringLiteral("value")).toString();
                    }
                }
                return false;
            }
        }
        return false;
    }

    // Appends delta edits onto an existing ordered edit list while preserving all pre-topology
    // steps and coalescing scalar edits within the trailing scalar segment (preserving pure-scalar
    // behavior when no topology edits are present).
    static QJsonArray appendEdits(const QJsonArray &existing,
                                  const QJsonArray &delta,
                                  const QJsonObject &baselineTargets)
    {
        QJsonArray result = existing;
        // The Reader's 256-command limit applies to the entire unsaved draft.
        // A deletion that fits on its own may consume all remaining slots. Keep
        // small transactions, mixed edits and ungrouped high-fanout nodes intact.
        if (delta.size() > 1 && existing.size() + delta.size() >= 256
            && canGroupRemovals(existing, delta)) {
            result.append(QJsonObject{{"kind", "remove-selection"}, {"items", delta}});
            return result;
        }
        qsizetype lastTopo = lastTopologyIndex(result);
        for (const QJsonValue &val : delta) {
            const QJsonObject edit = val.toObject();
            if (isTopologyEdit(edit)) {
                result.append(edit);
                lastTopo = result.size() - 1;
                continue;
            }
            const QString key = scalarEditKey(edit);
            QJsonArray next;
            for (qsizetype i = 0; i < result.size(); ++i) {
                if (i <= lastTopo || scalarEditKey(result.at(i).toObject()) != key)
                    next.append(result.at(i));
            }
            if (!(lastTopo < 0 && matchesBaselineScalar(edit, baselineTargets))) {
                next.append(edit);
            }
            result = next;
        }
        return result;
    }

    void clear()
    {
        m_entries.clear();
        m_currentIndex = -1;
        m_savedIndex = -1;
        m_cachedBytes = 0;
    }

    void reset(const QJsonObject &baselineReply)
    {
        clear();
        Entry entry;
        entry.acceptedReply = baselineReply;
        entry.editsFromBaseline = {};
        entry.approxBytes = estimateBytes(entry.acceptedReply, entry.editsFromBaseline);
        m_entries.append(entry);
        m_currentIndex = 0;
        m_savedIndex = 0;
        m_cachedBytes = entry.approxBytes;
    }

    void push(const QJsonObject &acceptedReply,
              const QJsonArray &editsFromBaseline,
              int maxEntries = MaxEntries,
              qsizetype maxBytes = MaxCachedBytes)
    {
        if (m_currentIndex < 0) {
            reset(acceptedReply);
            return;
        }
        // Discard any redo branch above currentIndex.
        while (m_entries.size() > m_currentIndex + 1) {
            m_cachedBytes -= m_entries.last().approxBytes;
            m_entries.removeLast();
        }
        if (m_savedIndex > m_currentIndex)
            m_savedIndex = -1;

        Entry entry;
        entry.acceptedReply = acceptedReply;
        entry.editsFromBaseline = editsFromBaseline;
        entry.approxBytes = estimateBytes(entry.acceptedReply, entry.editsFromBaseline);
        m_entries.append(entry);
        m_cachedBytes += entry.approxBytes;
        m_currentIndex = static_cast<int>(m_entries.size()) - 1;

        // Enforce entry-count and byte-size caps by evicting the oldest entries while keeping at
        // least the previous and current snapshots when possible.
        const int entryCap = qMax(2, maxEntries);
        while (m_entries.size() > entryCap || (m_entries.size() > 2 && m_cachedBytes > maxBytes)) {
            m_cachedBytes -= m_entries.first().approxBytes;
            m_entries.removeFirst();
            --m_currentIndex;
            if (m_savedIndex >= 0)
                --m_savedIndex;
        }
    }

    bool canUndo() const { return m_currentIndex > 0; }
    bool canRedo() const { return m_currentIndex >= 0 && m_currentIndex + 1 < m_entries.size(); }
    int currentIndex() const { return m_currentIndex; }
    int savedIndex() const { return m_savedIndex; }
    int count() const { return static_cast<int>(m_entries.size()); }
    qsizetype cachedBytes() const { return m_cachedBytes; }
    bool isAtSavedState() const { return m_currentIndex >= 0 && m_currentIndex == m_savedIndex; }

    Snapshot undo()
    {
        if (!canUndo())
            return {};
        --m_currentIndex;
        return {m_entries.at(m_currentIndex).acceptedReply, m_entries.at(m_currentIndex).editsFromBaseline};
    }

    Snapshot redo()
    {
        if (!canRedo())
            return {};
        ++m_currentIndex;
        return {m_entries.at(m_currentIndex).acceptedReply, m_entries.at(m_currentIndex).editsFromBaseline};
    }

private:
    static bool canGroupRemovals(const QJsonArray &existing, const QJsonArray &delta)
    {
        // Match the Reader's combined selection budget, counting every item
        // and every explicitly authorized incident edge.
        qsizetype remaining = 4096;
        const auto consume = [&](const QJsonArray &items) {
            for (const auto &value : items) {
                const auto item = value.toObject();
                const auto kind = item.value("kind").toString();
                if (kind != QLatin1String("remove-edge") && kind != QLatin1String("remove-node"))
                    return false;
                remaining -= 1 + item.value("edgeIds").toArray().size();
                if (remaining < 0) return false;
            }
            return true;
        };
        if (!consume(delta)) return false;
        for (const auto &value : existing) {
            const auto edit = value.toObject();
            if (edit.value("kind") == QLatin1String("remove-selection")
                && !consume(edit.value("items").toArray())) return false;
        }
        return true;
    }

    struct Entry {
        QJsonObject acceptedReply;
        QJsonArray editsFromBaseline;
        qsizetype approxBytes = 0;
    };

    static qsizetype estimateBytes(const QJsonObject &reply, const QJsonArray &edits)
    {
        const qsizetype sourceBytes = reply.value(QStringLiteral("readResult")).toObject()
            .value(QStringLiteral("sourceText")).toString().toUtf8().size();
        const qsizetype editsBytes = QJsonDocument(edits).toJson(QJsonDocument::Compact).size();
        // Account for both raw sourceText and parsed JSON structures in the cached reply.
        return sourceBytes * 2 + editsBytes + 256;
    }

    QVector<Entry> m_entries;
    int m_currentIndex = -1;
    int m_savedIndex = -1;
    qsizetype m_cachedBytes = 0;
};
