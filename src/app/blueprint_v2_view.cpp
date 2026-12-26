#include "app/blueprint_v2_view.h"
#include "app/blueprint_v2_router.h"
#include "ui/theme.h"

#include "app/node_template_dialog.h"
#include <QTimer>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QGraphicsLineItem>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsSceneHelpEvent>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPair>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPolygonF>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QStyleOptionGraphicsItem>
#include <QTextDocument>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace {

constexpr qreal NodeWidth = 336.0;
qreal headerHeight() { return std::max(32.0, QFontMetricsF(QApplication::font()).height() + 10.0); }
qreal portRowPitch() { return std::max(32.0, headerHeight()); }
qreal portBaseY()
{
    const auto textHeight = QFontMetricsF(QApplication::font()).height();
    return std::max(94.0, headerHeight() + 2 * textHeight + 10 + portRowPitch() / 2);
}

// Preserve document indices while numbering each side independently.
struct PortRows {
    int left = 0;
    int right = 0;

    int append(bool output) { return output ? right++ : left++; }
    int count() const { return std::max(left, right); }
};

QString nodeName(const QJsonObject &node)
{
    const auto properties = node["data"].toObject()["properties"].toObject();
    const QString name = properties["name"].toString().trimmed();
    if (!name.isEmpty())
        return name;
    const QString label = properties["label"].toString().trimmed();
    return !label.isEmpty() ? label : node["title"].toString(BlueprintV2View::tr("Unknown node"));
}

QString nodeRoleName(const QString &type)
{
    if (type == "org.blueprint.qt/start") return BlueprintV2View::tr("Start");
    if (type == "org.blueprint.qt/end") return BlueprintV2View::tr("End");
    if (type == "org.blueprint.qt/ui-page") return BlueprintV2View::tr("Page");
    if (type == "org.blueprint.qt/logic-module") return BlueprintV2View::tr("Logic");
    return {};
}

QString libraryHint(const QString &type)
{
    if (type == "org.blueprint.qt/start") return BlueprintV2View::tr("Start the flow here. Connect to the first task.");
    if (type == "org.blueprint.qt/end") return BlueprintV2View::tr("Connect the last task here to finish startup.");
    if (type == "org.blueprint.qt/ui-page") return BlueprintV2View::tr("Show data and let users interact with a window.");
    if (type == "org.blueprint.qt/logic-module") return BlueprintV2View::tr("Process inputs and pass the results to another node.");
    return BlueprintV2View::tr("Drag to place a node or press Enter to add it.");
}

QString libraryName(const BlueprintV2CatalogNode &entry)
{
    if (entry.typeId == "org.blueprint.qt/logic-module") return BlueprintV2View::tr("Logic module");
    if (entry.typeId == "org.blueprint.qt/ui-page") return BlueprintV2View::tr("User interface page");
    const auto name = nodeRoleName(entry.typeId);
    return name.isEmpty() ? entry.displayName : name;
}

QString categoryName(const QString &category)
{
    return category == "org.blueprint.qt" ? BlueprintV2View::tr("Qt Widgets") : category;
}

QString cardTitle(const QJsonObject &node)
{
    return nodeName(node).simplified();
}

QString nodeDescription(const QJsonObject &node)
{
    if (node["kind"] == "known") {
        if (node["typeId"] == "org.blueprint.qt/start")
            return BlueprintV2View::tr("Execution starts here");
        if (node["typeId"] == "org.blueprint.qt/end")
            return BlueprintV2View::tr("The startup flow ends here");
    }
    const auto description = node["data"].toObject()["properties"].toObject()["description"].toString();
    if (!description.isEmpty())
        return description;
    return node["title"].toString() == nodeName(node) ? QString() : node["title"].toString();
}

QString portCaption(const QString &kind, bool output, const QString &name)
{
    const auto label = kind == "control"
        ? (output ? BlueprintV2View::tr("Execute out") : BlueprintV2View::tr("Execute in"))
        : (output ? BlueprintV2View::tr("Data out") : BlueprintV2View::tr("Data in"));
    return name.isEmpty() ? label : label + QStringLiteral(" · ") + name.simplified();
}

constexpr qreal PortRadius = 5.0;
constexpr qreal OutputPortHitRadius = 12.0;
constexpr qreal InputPortHitRadius = 14.0;
constexpr qreal EdgeHitWidth = 12.0;
constexpr qreal FitMargin = 40.0;
constexpr qreal DefaultHorizontalPitch = 384.0;
constexpr qreal DefaultVerticalGap = 96.0;
constexpr qreal MinRestoreZoom = 0.1;
constexpr qreal MaxRestoreZoom = 4.0;
constexpr qreal ScenePadding = 2000.0;
constexpr qreal MaximumCoordinate = 1.0e7;

qreal clampInteractiveZoom(qreal zoom)
{
    return std::clamp(zoom, BlueprintV2View::MinZoom, BlueprintV2View::MaxZoom);
}

qreal clampRestoredZoom(qreal zoom)
{
    return std::clamp(zoom, MinRestoreZoom, MaxRestoreZoom);
}

bool isFinitePoint(const QPointF &point)
{
    return std::isfinite(point.x()) && std::isfinite(point.y())
           && std::fabs(point.x()) <= MaximumCoordinate && std::fabs(point.y()) <= MaximumCoordinate;
}

QPointF boundedPosition(const QPointF &position, qreal limit)
{
    return {std::clamp(position.x(), -limit, limit), std::clamp(position.y(), -limit, limit)};
}

bool isValidPersistableId(const QString &id)
{
    if (id.isEmpty() || id.size() > 4096 || id != id.trimmed()) {
        return false;
    }
    for (const QChar c : id) {
        const ushort code = c.unicode();
        if (code < 0x20 || code == 0x7f) {
            return false;
        }
    }
    return true;
}

qreal snapCoord(qreal value)
{
    return std::round(value / BlueprintV2View::GridStep) * BlueprintV2View::GridStep;
}

QPointF snapToGrid(const QPointF &point)
{
    return QPointF(snapCoord(point.x()), snapCoord(point.y()));
}

bool isLibraryActivation(const QKeyEvent *event)
{
    return (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
           && (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && !event->isAutoRepeat();
}

QPointF panToRevealCard(const QRectF &card, const QRectF &viewport)
{
    // When a card is larger than the view, keep its title and left edge in reach.
    const auto shift = [](qreal start, qreal end, qreal low, qreal high) {
        if (start < low || end - start > high - low) return start - low;
        return std::max<qreal>(0, end - high);
    };
    return {shift(card.left(), card.right(), viewport.left(), viewport.right()),
            shift(card.top(), card.bottom(), viewport.top(), viewport.bottom())};
}

QPointF libraryNodePosition(const QRectF &card, const QRectF &viewport, QVector<QRectF> &occupied, bool snap)
{
    constexpr qreal gap = BlueprintV2View::GridStep;
    const auto up = [snap](qreal n) { return snap ? std::ceil(n / gap) * gap : n; };
    const auto down = [snap](qreal n) { return snap ? std::floor(n / gap) * gap : n; };
    const QRectF padded = card.adjusted(-gap, -gap, gap, gap);
    // The nearest grid point at a layout boundary can lie outside the file format.
    const qreal limit = down(MaximumCoordinate);
    const QPointF desired = viewport.center() - card.center();
    const QPointF center = boundedPosition(snap ? snapToGrid(desired) : desired, limit);
    QRectF obstruction;
    for (const auto &other : std::as_const(occupied))
        if (padded.translated(center).intersects(other)) obstruction |= other;
    if (obstruction.isEmpty()) return center;

    // Sweep a fixed number of rows in both directions. Jump past whole cards,
    // including their port hit areas, instead of probing every grid cell.
    std::sort(occupied.begin(), occupied.end(), [](const QRectF &a, const QRectF &b) {
        return a.left() < b.left();
    });
    QPointF best;
    qreal bestPan = std::numeric_limits<qreal>::infinity();
    qreal bestDistance = bestPan;
    for (qreal row : {center.y(), up(obstruction.bottom() - padded.top()), down(obstruction.top() - padded.bottom()),
                      up(viewport.top() - card.top()), down(viewport.bottom() - card.bottom())}) {
        const qreal y = std::clamp(row, -limit, limit);
        qreal right = center.x(), left = center.x();
        for (const auto &other : std::as_const(occupied))
            if (padded.translated(right, y).intersects(other)) right = up(other.right() - padded.left());
        for (auto it = occupied.crbegin(); it != occupied.crend(); ++it)
            if (padded.translated(left, y).intersects(*it)) left = down(it->left() - padded.right());
        for (const QPointF position : {QPointF(right, y), QPointF(left, y)}) {
            // Clamping after a horizontal sweep could place the card back on its neighbour.
            if (!isFinitePoint(position)) continue;
            const auto pan = panToRevealCard(card.translated(position), viewport);
            const qreal scroll = QPointF::dotProduct(pan, pan);
            const auto delta = position - center;
            const qreal distance = QPointF::dotProduct(delta, delta);
            if (scroll < bestPan || (scroll == bestPan && distance < bestDistance)) {
                best = position;
                bestPan = scroll;
                bestDistance = distance;
            }
        }
    }
    return best;
}

QPolygonF arrowPolygonForLine(const QLineF &line)
{
    const QPointF tip = line.p2();
    const QPointF delta = line.p2() - line.p1();
    const qreal len = std::hypot(delta.x(), delta.y());
    if (len <= 1e-6) {
        return {};
    }
    const QPointF dir = delta / len;
    const QPointF normal(-dir.y(), dir.x());
    const qreal length = std::min(len, 10.0);
    return QPolygonF{tip, tip - dir * length + normal * 4.5, tip - dir * length - normal * 4.5};
}

class V2GraphicsScene final : public QGraphicsScene
{
public:
    V2GraphicsScene(QObject *parent, QLabel *warning)
        : QGraphicsScene(parent), m_warning(warning)
    {
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, &V2GraphicsScene::reroute);
    }

    void scheduleRoutes()
    {
        if (!mouseGrabberItem()) reroute();
        else if (!m_timer.isActive()) m_timer.start(16);
    }

    void reroute();
    void flushPendingRoutes()
    {
        if (m_timer.isActive()) reroute();
    }

    void retranslateWarning()
    {
        m_warning->setText(BlueprintV2View::tr("A connection is blocked. Move overlapping cards apart."));
    }

    void resetRoutes()
    {
        m_timer.stop();
        m_warning->hide();
    }

private:
    QTimer m_timer;
    QLabel *m_warning;


protected:
    void helpEvent(QGraphicsSceneHelpEvent *event) override;

    void drawBackground(QPainter *painter, const QRectF &rect) override
    {
        const auto &colors = EditorTheme::colors();
        painter->save();
        const QTransform transform = painter->worldTransform();
        const qreal scale = std::hypot(transform.m11(), transform.m12());
        QRectF paintRect = rect;
        if (scale > 0.0 && std::isfinite(scale)) {
            const qreal margin = 1.0 / scale;
            paintRect.adjust(-margin, -margin, margin, margin);
        }
        painter->fillRect(paintRect, colors.canvas);
        if (scale > 0.0 && std::isfinite(scale)) {
            qreal spacing = BlueprintV2View::GridStep;
            while (spacing * scale < 16.0 || rect.width() / spacing > 512.0
                   || rect.height() / spacing > 512.0) {
                spacing *= 2.0;
            }
            painter->setRenderHint(QPainter::Antialiasing, true);
            const qreal startX = std::ceil(paintRect.left() / spacing) * spacing;
            const qreal startY = std::ceil(paintRect.top() / spacing) * spacing;
            QPen dot(colors.gridMajor, 1.8, Qt::SolidLine, Qt::RoundCap);
            dot.setCosmetic(true);
            painter->setPen(dot);
            QVector<QPointF> row;
            for (int i = 0; i <= 512 && startX + i * spacing <= paintRect.right(); ++i)
                row.append(QPointF(startX + i * spacing, 0));
            painter->translate(0, startY);
            for (int j = 0; j <= 512 && startY + j * spacing <= paintRect.bottom(); ++j) {
                painter->drawPoints(row.constData(), int(row.size()));
                painter->translate(0, spacing);
            }
        }
        painter->restore();
    }
};

class V2EdgeItem;
class V2NodeItem;

class V2NodeLibraryTree final : public QTreeWidget
{
public:
    V2NodeLibraryTree(std::function<bool()> canDragQuery,
                      std::function<void(const QString &)> activateCallback,
                      QWidget *parent = nullptr)
        : QTreeWidget(parent)
        , m_canDragQuery(std::move(canDragQuery))
        , m_activateCallback(std::move(activateCallback))
    {
        setHeaderHidden(true);
        setColumnCount(1);
        setRootIsDecorated(true);
        setIndentation(14);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setDragDropMode(QAbstractItemView::DragOnly);
        setDefaultDropAction(Qt::CopyAction);
        setUniformRowHeights(true);
    }

protected:
    void startDrag(Qt::DropActions supportedActions) override
    {
        Q_UNUSED(supportedActions);
        if (m_canDragQuery && !m_canDragQuery()) {
            return;
        }
        QTreeWidgetItem *item = currentItem();
        if (!item) {
            return;
        }
        const QString typeId = item->data(0, Qt::UserRole).toString();
        if (typeId.isEmpty()) {
            return;
        }
        auto *mime = new QMimeData;
        mime->setData(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType), typeId.toUtf8());
        mime->setText(typeId);
        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->exec(Qt::CopyAction);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (isLibraryActivation(event)) {
            QTreeWidgetItem *item = currentItem();
            const QString typeId = item ? item->data(0, Qt::UserRole).toString() : QString();
            if (!typeId.isEmpty() && m_activateCallback) {
                m_activateCallback(typeId);
                event->accept();
                return;
            }
        }
        QTreeWidget::keyPressEvent(event);
    }

private:
    std::function<bool()> m_canDragQuery;
    std::function<void(const QString &)> m_activateCallback;
};

} // namespace

struct BlueprintV2GroupDragState
{
    bool active = false;
    bool moved = false;
    V2NodeItem *anchorNode = nullptr;
    QPointF anchorStartPos;
    QPointF pressScenePos;
    QVector<QPair<V2NodeItem *, QPointF>> members;

    void reset()
    {
        active = false;
        moved = false;
        anchorNode = nullptr;
        anchorStartPos = QPointF();
        pressScenePos = QPointF();
        members.clear();
    }
};

struct BlueprintV2PortDragState
{
    bool active = false;
    int sourceNodeIndex = -1;
    int sourcePortIndex = -1;
    QString sourceNodeId;
    QString sourcePortId;
    V2NodeItem *sourceNode = nullptr;
    V2NodeItem *hoveredTargetNode = nullptr;
    int hoveredTargetPortIndex = -1;
    QGraphicsPathItem *previewItem = nullptr;
    bool hasSuggestedInputs = false;

    void clearFields()
    {
        active = false;
        sourceNodeIndex = -1;
        sourcePortIndex = -1;
        sourceNodeId.clear();
        sourcePortId.clear();
        sourceNode = nullptr;
        hoveredTargetNode = nullptr;
        hoveredTargetPortIndex = -1;
        previewItem = nullptr;
        hasSuggestedInputs = false;
    }
};

namespace {

// Index the document once per gesture, never on every mouse move.
struct PortDragContext
{
    QSet<QPair<QString, QString>> connectedInputs;
    bool qtWidgets = false;
    QSet<QString> controlSuccessors;
    QSet<QString> nodesWithOtherPredecessors;
    QSet<QString> controlAncestors;

    PortDragContext(const QJsonObject &document, const QString &sourceId, bool controlDrag)
    {
        const auto units = document.value(QStringLiteral("units")).toArray();
        qtWidgets = units.size() == 1
                    && units.first().toObject().value(QStringLiteral("targetId")) == QStringLiteral("org.blueprint.qt/widgets");
        QHash<QString, QStringList> predecessors;
        for (const auto &key : {QStringLiteral("edges"), QStringLiteral("channels")}) {
            const auto links = document.value(key).toArray();
            for (const auto &link : links) {
                const auto edge = link.toObject();
                const auto target = edge.value(QStringLiteral("target")).toObject();
                const auto id = target.value(QStringLiteral("nodeId")).toString();
                connectedInputs.insert({id, target.value(QStringLiteral("portId")).toString()});
                if (qtWidgets && key == QStringLiteral("edges") && edge.value(QStringLiteral("kind")) == QStringLiteral("control")) {
                    const auto from = edge.value(QStringLiteral("source")).toObject().value(QStringLiteral("nodeId")).toString();
                    if (controlDrag) predecessors[id].append(from);
                    if (from == sourceId) {
                        controlSuccessors.insert(id);
                    } else {
                        nodesWithOtherPredecessors.insert(id);
                    }
                }
            }
        }
        // Connecting to any upstream node would close a cycle.
        if (qtWidgets && controlDrag) {
            QStringList pending{sourceId};
            while (!pending.isEmpty()) {
                const auto incoming = predecessors.take(pending.takeLast());
                for (const auto &id : incoming) {
                    if (controlAncestors.contains(id)) continue;
                    controlAncestors.insert(id);
                    pending.append(id);
                }
            }
        }
    }

    bool differentPredecessor(const QString &id) const
    {
        return nodesWithOtherPredecessors.contains(id)
               || (!controlSuccessors.isEmpty() && !controlSuccessors.contains(id));
    }
};

class V2NodeItem final : public QGraphicsRectItem
{
public:
    struct PortVisual {
        QString id;
        QString name;
        QString direction;
        QString kind;
        QString typeId;
        bool isOutput = false;
        bool isInput = false;
        bool duplicateId = false;
        qreal localY = portBaseY();
    };

    V2NodeItem(int sourceIndex,
               const QString &nodeId,
               const QString &typeId,
               bool known,
               bool duplicateId,
               const QRectF &rect,
               const QJsonObject &node,
               QVector<PortVisual> ports,
               std::shared_ptr<BlueprintV2GroupDragState> groupDrag,
               std::function<bool()> gridSnapQuery,
               std::function<bool()> portDragEnabledQuery,
               std::function<void(int, const QPointF &)> positionCallback,
               std::function<void(int, int)> portDragStartCallback,
               std::function<void(const QPointF &)> portDragMoveCallback,
               std::function<void(const QPointF &)> portDragFinishCallback,
               std::function<void(int)> doubleClickCallback)
        : QGraphicsRectItem(rect)
        , m_sourceIndex(sourceIndex)
        , m_nodeId(nodeId)
        , m_typeId(typeId)
        , m_known(known)
        , m_duplicateId(duplicateId)
        , m_ports(std::move(ports))
        , m_groupDrag(std::move(groupDrag))
        , m_gridSnapQuery(std::move(gridSnapQuery))
        , m_portDragEnabledQuery(std::move(portDragEnabledQuery))
        , m_positionCallback(std::move(positionCallback))
        , m_portDragStartCallback(std::move(portDragStartCallback))
        , m_portDragMoveCallback(std::move(portDragMoveCallback))
        , m_portDragFinishCallback(std::move(portDragFinishCallback))
        , m_doubleClickCallback(std::move(doubleClickCallback))
    {
        setData(0, sourceIndex);
        setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
        setAcceptHoverEvents(true);
        setZValue(1.0);

        const auto &colors = EditorTheme::colors();
        const QString title = cardTitle(node);
        const QString description = nodeDescription(node).simplified();
        const QString role = node["kind"] == "known" ? nodeRoleName(node["typeId"].toString()) : QString();
        const bool showRole = !role.isEmpty() && role.compare(title, Qt::CaseInsensitive) != 0;
        const auto addLine = [&](const QString &text, qreal y, bool bold, bool right = false,
                                 bool paired = false) {
            auto *line = new QGraphicsTextItem(this);
            auto font = QApplication::font();
            font.setBold(bold);
            line->setFont(font);
            line->document()->setDocumentMargin(0);
            const qreal reserved = bold && showRole ? rect.width() / 3 + 8 : 0;
            const qreal available = paired ? rect.width() / 2 - 22 : rect.width() - 32 - reserved;
            const auto visible = QFontMetricsF(font).elidedText(text, Qt::ElideRight, available);
            line->setPlainText(visible);
            if (visible != text && y >= portBaseY())
                line->setToolTip(QStringLiteral("<qt>%1</qt>").arg(text.toHtmlEscaped()));
            line->setDefaultTextColor(y > headerHeight() && y < portBaseY() ? colors.textMuted : colors.text);
            const auto size = line->boundingRect().size();
            line->setPos(right ? rect.width() - 16 - size.width() : 16, y - size.height() / 2);
            line->setAcceptedMouseButtons(Qt::NoButton);
            if (right && y < headerHeight()) {
                m_roleBadge = line->mapRectToParent(line->boundingRect()).adjusted(-7, -2, 7, 2);
                line->setDefaultTextColor(categoryColor());
            }
            return line;
        };
        addLine(title, headerHeight() / 2, true);
        if (showRole)
            addLine(QFontMetricsF(QApplication::font()).elidedText(role, Qt::ElideRight, rect.width() / 3 - 8),
                    headerHeight() / 2, false, true);
        const QFontMetricsF metrics(QApplication::font());
        const auto first = metrics.elidedText(description, Qt::ElideRight, rect.width() - 32);
        const auto split = first == description ? description.size() : std::max<qsizetype>(0, first.size() - 1);
        const qreal divider = portBaseY() - portRowPitch() / 2;
        const qreal middle = (headerHeight() + divider) / 2;
        if (split < description.size()) {
            // Font fallback can make the actual CJK line boxes taller than the base font.
            auto *top = addLine(description.left(split), middle, false);
            auto *bottom = addLine(description.mid(split), middle, false);
            top->setY(middle - top->boundingRect().height() - 0.5);
            bottom->setY(middle + 0.5);
        } else if (!description.isEmpty()) {
            addLine(description, middle, false);
        }
        PortRows rows;
        for (const auto &port : m_ports)
            rows.append(port.isOutput);
        PortRows current;
        for (const auto &port : m_ports) {
            const auto row = current.append(port.isOutput);
            const bool paired = row < std::min(rows.left, rows.right);
            addLine(portCaption(port.kind, port.isOutput, port.name), port.localY, false, port.isOutput, paired);
        }
        setToolTip(QStringLiteral("<qt>%1<br>%2</qt>").arg(title.toHtmlEscaped(), description.toHtmlEscaped()));

        if (m_duplicateId) {
            setToolTip(BlueprintV2View::tr(
                "Duplicate node ID — movable in session via source index, omitted when saving layout."));
        }
    }

    int sourceIndex() const { return m_sourceIndex; }
    const QString &nodeId() const { return m_nodeId; }
    bool isKnown() const { return m_known; }
    bool isDuplicateId() const { return m_duplicateId; }
    const QVector<PortVisual> &ports() const { return m_ports; }

    void setPosSuppressed(const QPointF &position)
    {
        m_suppressSnap = true;
        setPos(position);
        m_suppressSnap = false;
    }

    void addEdge(V2EdgeItem *edge)
    {
        if (edge && !m_edges.contains(edge)) {
            m_edges.append(edge);
        }
    }

    void clearEdges()
    {
        m_edges.clear();
    }

    QPointF portLocalPos(int portIndex) const
    {
        if (portIndex < 0 || portIndex >= m_ports.size()) {
            return rect().center();
        }
        const PortVisual &port = m_ports.at(portIndex);
        const qreal localX = port.isOutput ? rect().width() : 0.0;
        return QPointF(localX, port.localY);
    }

    QPointF portScenePos(int portIndex) const
    {
        return mapToScene(portLocalPos(portIndex));
    }

    int outputPortAt(const QPointF &localPos) const
    {
        if (m_duplicateId || m_nodeId.isEmpty()) {
            return -1;
        }
        int bestIndex = -1;
        qreal bestDistance = OutputPortHitRadius + 1.0;
        for (int i = 0; i < m_ports.size(); ++i) {
            const PortVisual &port = m_ports.at(i);
            if (!port.isOutput || port.duplicateId || port.id.isEmpty()) {
                continue;
            }
            const qreal dist = QLineF(portLocalPos(i), localPos).length();
            if (dist <= OutputPortHitRadius && dist < bestDistance) {
                bestDistance = dist;
                bestIndex = i;
            }
        }
        return bestIndex;
    }

    int inputPortAt(const QPointF &localPos) const
    {
        if (m_duplicateId || m_nodeId.isEmpty()) {
            return -1;
        }
        int bestIndex = -1;
        qreal bestDistance = InputPortHitRadius + 1.0;
        for (int i = 0; i < m_ports.size(); ++i) {
            const PortVisual &port = m_ports.at(i);
            if (!port.isInput || port.duplicateId || port.id.isEmpty()) {
                continue;
            }
            const qreal dist = QLineF(portLocalPos(i), localPos).length();
            if (dist <= InputPortHitRadius && dist < bestDistance) {
                bestDistance = dist;
                bestIndex = i;
            }
        }
        return bestIndex;
    }

    // Suggestions only. The registry can allow conversions and multiple
    // connections, so every unambiguous input still goes to Core on drop.
    bool showPortSuggestions(const V2NodeItem &source, const PortVisual &output,
                             const PortDragContext &context)
    {
        m_dragWarnings.fill(QString(), m_ports.size());
        bool found = false;
        for (int i = 0; i < m_ports.size(); ++i) {
            const auto &input = m_ports.at(i);
            if (!input.isInput || input.id.isEmpty() || input.duplicateId || m_duplicateId || m_nodeId.isEmpty()) {
                continue;
            }
            if (!source.isKnown() || !isKnown()) {
                m_dragWarnings[i] = BlueprintV2View::tr("A node definition is unavailable.");
            } else if (output.kind != input.kind) {
                m_dragWarnings[i] = BlueprintV2View::tr("Port kinds differ.");
            } else if (output.typeId != input.typeId) {
                m_dragWarnings[i] = BlueprintV2View::tr("Port types differ.");
            } else if (context.connectedInputs.contains({m_nodeId, input.id})) {
                m_dragWarnings[i] = BlueprintV2View::tr("This input already has a connection.");
            } else if (context.qtWidgets && this == &source) {
                m_dragWarnings[i] = BlueprintV2View::tr("Both ports are on the same node.");
            } else if (input.kind == QStringLiteral("control") && !context.controlSuccessors.isEmpty()) {
                m_dragWarnings[i] = BlueprintV2View::tr("This Qt control output already has a connection.");
            } else if (context.controlAncestors.contains(m_nodeId)) {
                m_dragWarnings[i] = BlueprintV2View::tr("This may create a control flow cycle.");
            } else if (context.qtWidgets && input.kind == QStringLiteral("control")
                       && source.m_typeId == QStringLiteral("org.blueprint.qt/ui-page")
                       && m_typeId != QStringLiteral("org.blueprint.qt/end")) {
                m_dragWarnings[i] = BlueprintV2View::tr("Try connecting the Qt UI Page directly to End.");
            } else if (context.qtWidgets && input.kind == QStringLiteral("data") && input.name != output.name) {
                m_dragWarnings[i] = BlueprintV2View::tr("Qt data port names differ.");
            } else if (input.kind == QStringLiteral("data") && context.differentPredecessor(m_nodeId)) {
                m_dragWarnings[i] = BlueprintV2View::tr("Check the previous node in the control flow.");
            } else {
                found = true;
            }
        }
        update();
        return found;
    }

    QString dragWarning(int portIndex) const { return m_dragWarnings.value(portIndex); }

    void setActiveSourcePort(int portIndex)
    {
        if (m_activeSourcePort == portIndex) {
            return;
        }
        m_activeSourcePort = portIndex;
        update();
    }

    void setHighlightedInputPort(int portIndex)
    {
        if (m_highlightedInputPort == portIndex) {
            return;
        }
        m_highlightedInputPort = portIndex;
        update();
    }

    void setPortDragActive(bool active)
    {
        m_portDragActive = active;
        if (active) {
            m_suppressPortDragGesture = false;
        }
    }

    void cancelPortDrag()
    {
        if (m_portDragActive) {
            m_portDragActive = false;
            m_suppressPortDragGesture = true;
        }
        m_activeSourcePort = -1;
        m_highlightedInputPort = -1;
        m_dragWarnings.clear();
        update();
    }

    QRectF boundingRect() const override
    {
        return rect().adjusted(-OutputPortHitRadius, -4.0, OutputPortHitRadius, 4.0);
    }

    QPainterPath shape() const override
    {
        // The scene hit-tests this shape before delivering a press. A port is
        // centred on the card edge, so even its centre may round outside the
        // rectangle when the view is zoomed out.
        QPainterPath hit;
        hit.setFillRule(Qt::WindingFill);
        hit.addRect(rect());
        for (int i = 0; i < m_ports.size(); ++i) {
            const auto &port = m_ports.at(i);
            if (port.isOutput && !port.duplicateId && !port.id.isEmpty())
                hit.addEllipse(portLocalPos(i), OutputPortHitRadius, OutputPortHitRadius);
        }
        return hit;
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override
    {
        Q_UNUSED(option);
        Q_UNUSED(widget);

        const auto &colors = EditorTheme::colors();
        const QRectF r = rect();
        const bool selected = isSelected();

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        QPainterPath cardPath;
        constexpr qreal cornerRadius = 10.0;
        cardPath.addRoundedRect(r, cornerRadius, cornerRadius);
        painter->setPen(Qt::NoPen);
        for (int i = 3; i > 0; --i) {
            painter->setBrush(QColor(0, 0, 0, EditorTheme::theme() == EditorTheme::Theme::Dark ? 20 : 7));
            painter->drawRoundedRect(r.adjusted(-i * .5, 0, i * .5, i + 1), cornerRadius, cornerRadius);
        }
        const QColor bodyColor = selected ? colors.nodeSelectedBody : colors.nodeBody;
        painter->fillPath(cardPath, bodyColor);
        painter->save();
        painter->setClipPath(cardPath);
        const QColor category = categoryColor();
        painter->fillRect(QRectF(r.left(), r.top(), 4, r.height()), category);
        if (!m_roleBadge.isEmpty()) {
            QColor tint = category;
            tint.setAlpha(24);
            painter->setBrush(tint);
            painter->drawRoundedRect(m_roleBadge, 6, 6);
        }
        painter->setPen(QPen(colors.gridMajor, 1.0));
        painter->drawLine(QPointF(16, headerHeight()), QPointF(r.right() - 16, headerHeight()));
        if (!m_ports.isEmpty()) {
            const qreal y = portBaseY() - portRowPitch() / 2;
            painter->drawLine(QPointF(16, y), QPointF(r.right() - 16, y));
        }
        painter->restore();

        QPen borderPen(selected ? colors.selection
                                : (m_hovered ? colors.nodeHover
                                             : (m_known ? colors.border : colors.textMuted)),
                       selected ? 2.0 : (m_hovered ? 1.5 : 1.0));
        borderPen.setStyle(m_known ? Qt::SolidLine : Qt::DashLine);
        painter->setPen(borderPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(cardPath);

        // Port anchor indicators on left (in) and right (out) edges.
        for (int i = 0; i < m_ports.size(); ++i) {
            const PortVisual &port = m_ports.at(i);
            const QPointF center(port.isOutput ? r.width() : 0.0, port.localY);
            const bool isHighlightedInput = (i == m_highlightedInputPort && port.isInput);
            const bool draggingToInput = !m_dragWarnings.isEmpty() && port.isInput;
            const bool ambiguousInput = draggingToInput && (m_duplicateId || m_nodeId.isEmpty()
                                                            || port.duplicateId || port.id.isEmpty());
            const bool isActiveSource = (i == m_activeSourcePort && port.isOutput);
            const bool isHoveredOutput = (i == m_hoveredOutputPort && port.isOutput);

            const auto drawAnchor = [&](qreal radius) {
                if (port.kind == "control") {
                    painter->drawPolygon(QPolygonF{center + QPointF(-radius, -radius),
                                                   center + QPointF(radius, 0),
                                                   center + QPointF(-radius, radius)});
                } else {
                    painter->drawEllipse(center, radius, radius);
                }
            };
            if (ambiguousInput) {
                painter->setPen(QPen(colors.textMuted, 1.5));
                painter->setBrush(colors.disabledSurface);
                drawAnchor(PortRadius);
            } else if (draggingToInput && m_dragWarnings.at(i).isEmpty()) {
                // A ring distinguishes suggested inputs even without colour.
                const qreal radius = PortRadius + (isHighlightedInput ? 4.0 : 3.0);
                painter->setPen(QPen(colors.accent, isHighlightedInput ? 3.0 : 2.0));
                painter->setBrush(colors.nodeBody);
                painter->drawEllipse(center, radius, radius);
                painter->setPen(Qt::NoPen);
                painter->setBrush(colors.accent);
                drawAnchor(PortRadius);
            } else if (isHighlightedInput) {
                // An unsuggested input is still a drop target for Core validation.
                painter->setPen(QPen(colors.accent, 2.5));
                painter->setBrush(colors.portInput);
                drawAnchor(PortRadius + 2.5);
            } else if (isActiveSource || isHoveredOutput) {
                painter->setPen(QPen(colors.accent, 2.5));
                painter->setBrush(colors.portOutput);
                drawAnchor(PortRadius + 2.0);
            } else {
                const QColor ink = port.isOutput ? colors.portOutput : colors.portInput;
                painter->setPen(QPen(ink, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter->setBrush(bodyColor);
                drawAnchor(PortRadius + 1);
                // A centre pin distinguishes input sockets from hollow output plugs.
                if (port.isInput) {
                    painter->setPen(Qt::NoPen);
                    painter->setBrush(ink);
                    painter->drawEllipse(center, 1.8, 1.8);
                }
            }
        }

        painter->restore();
    }

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = true;
        updateHoveredPort(event->pos());
        update();
        QGraphicsRectItem::hoverEnterEvent(event);
    }

    void hoverMoveEvent(QGraphicsSceneHoverEvent *event) override
    {
        updateHoveredPort(event->pos());
        QGraphicsRectItem::hoverMoveEvent(event);
    }

    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = false;
        if (m_hoveredOutputPort != -1) {
            m_hoveredOutputPort = -1;
            unsetCursor();
        }
        update();
        QGraphicsRectItem::hoverLeaveEvent(event);
    }

    void mousePressEvent(QGraphicsSceneMouseEvent *event) override
    {
        m_suppressPortDragGesture = false;
        if (event->button() == Qt::LeftButton && m_portDragEnabledQuery && m_portDragEnabledQuery()) {
            const int outPort = outputPortAt(event->pos());
            if (outPort >= 0) {
                if (m_portDragStartCallback) {
                    m_portDragStartCallback(m_sourceIndex, outPort);
                }
                event->accept();
                return;
            }
        }
        QGraphicsRectItem::mousePressEvent(event);
        if (event->button() == Qt::LeftButton && m_groupDrag && isSelected()) {
            m_groupDrag->reset();
            m_groupDrag->active = true;
            m_groupDrag->anchorNode = this;
            m_groupDrag->anchorStartPos = pos();
            m_groupDrag->pressScenePos = event->scenePos();
            bool hasAnchor = false;
            if (scene()) {
                for (QGraphicsItem *selected : scene()->selectedItems()) {
                    if (auto *node = dynamic_cast<V2NodeItem *>(selected)) {
                        m_groupDrag->members.append({node, node->pos()});
                        if (node == this) {
                            hasAnchor = true;
                        }
                    }
                }
            }
            if (!hasAnchor) {
                m_groupDrag->members.append({this, pos()});
            }
        }
    }

    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (m_portDragActive) {
            if (m_portDragMoveCallback) {
                m_portDragMoveCallback(event->scenePos());
            }
            event->accept();
            return;
        }
        if (m_suppressPortDragGesture) {
            event->accept();
            return;
        }
        if (m_groupDrag && m_groupDrag->active && m_groupDrag->anchorNode == this
            && (event->buttons() & Qt::LeftButton)) {
            const QPointF rawDelta = event->scenePos() - m_groupDrag->pressScenePos;
            QPointF anchorTarget = m_groupDrag->anchorStartPos + rawDelta;
            if (m_gridSnapQuery && m_gridSnapQuery()) {
                anchorTarget = snapToGrid(anchorTarget);
            }
            const QPointF commonDelta = anchorTarget - m_groupDrag->anchorStartPos;
            if (rawDelta.manhattanLength() > 0.0 || commonDelta.manhattanLength() > 0.0) {
                m_groupDrag->moved = true;
            }
            for (const auto &entry : m_groupDrag->members) {
                if (entry.first) {
                    entry.first->setPosSuppressed(entry.second + commonDelta);
                }
            }
            event->accept();
            return;
        }
        QGraphicsRectItem::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (m_portDragActive && event->button() == Qt::LeftButton) {
            m_portDragActive = false;
            if (m_portDragFinishCallback) {
                m_portDragFinishCallback(event->scenePos());
            }
            event->accept();
            return;
        }
        if (m_suppressPortDragGesture && event->button() == Qt::LeftButton) {
            m_suppressPortDragGesture = false;
            event->accept();
            return;
        }
        if (scene()) static_cast<V2GraphicsScene *>(scene())->reroute();
        const bool wasGroupDrag = m_groupDrag && m_groupDrag->active
                                  && m_groupDrag->anchorNode == this && m_groupDrag->moved;
        if (m_groupDrag && m_groupDrag->anchorNode == this) {
            m_groupDrag->reset();
        }
        if (wasGroupDrag) {
            event->accept();
            return;
        }
        QGraphicsRectItem::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && outputPortAt(event->pos()) < 0) {
            if (m_doubleClickCallback) {
                m_doubleClickCallback(m_sourceIndex);
            }
            event->accept();
            return;
        }
        QGraphicsRectItem::mouseDoubleClickEvent(event);
    }

    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;

private:
    void updateHoveredPort(const QPointF &localPos)
    {
        const bool canDrag = m_portDragEnabledQuery && m_portDragEnabledQuery();
        const int nextHovered = canDrag ? outputPortAt(localPos) : -1;
        if (nextHovered != m_hoveredOutputPort) {
            m_hoveredOutputPort = nextHovered;
            if (m_hoveredOutputPort >= 0) {
                setCursor(Qt::CrossCursor);
            } else {
                unsetCursor();
            }
            update();
        }
    }

    QColor categoryColor() const
    {
        const auto &c = EditorTheme::colors();
        if (!m_known) return c.textMuted;
        if (m_typeId == "org.blueprint.qt/start") return c.portCompatible;
        if (m_typeId == "org.blueprint.qt/end") return c.textMuted;
        if (m_typeId == "org.blueprint.qt/logic-module") return c.portOutput;
        return c.portInput;
    }

    QRectF m_roleBadge;
    int m_sourceIndex = -1;
    QString m_nodeId;
    QString m_typeId;
    bool m_known = false;
    bool m_duplicateId = false;
    bool m_hovered = false;
    bool m_suppressSnap = false;
    bool m_portDragActive = false;
    bool m_suppressPortDragGesture = false;
    QVector<QString> m_dragWarnings;
    int m_hoveredOutputPort = -1;
    int m_activeSourcePort = -1;
    int m_highlightedInputPort = -1;
    QVector<PortVisual> m_ports;
    QVector<V2EdgeItem *> m_edges;
    std::shared_ptr<BlueprintV2GroupDragState> m_groupDrag;
    std::function<bool()> m_gridSnapQuery;
    std::function<bool()> m_portDragEnabledQuery;
    std::function<void(int, const QPointF &)> m_positionCallback;
    std::function<void(int, int)> m_portDragStartCallback;
    std::function<void(const QPointF &)> m_portDragMoveCallback;
    std::function<void(const QPointF &)> m_portDragFinishCallback;
    std::function<void(int)> m_doubleClickCallback;
};

// The compiler only emits QT_DATA_INPUT_UNBOUND after resolving the control
// chain. Identify the endpoints in this view's snapshot, never in the message.
BlueprintV2IncidentEdgeInfo missingConnection(QGraphicsScene *scene, const QJsonObject &reply,
                                               const QJsonObject &diagnostic)
{
    if (diagnostic.value("code") != "QT_DATA_INPUT_UNBOUND" || !reply.value("semanticValid").toBool())
        return {};
    const auto document = reply.value("document").toObject();
    const auto units = document.value("units").toArray();
    if (units.size() != 1 || units.first().toObject().value("targetId") != "org.blueprint.qt/widgets"
        || !document.value("channels").toArray().isEmpty())
        return {};

    BlueprintV2IncidentEdgeInfo link;
    link.targetNodeId = diagnostic.value("nodeId").toString();
    link.targetPortId = diagnostic.value("portId").toString();
    if (link.targetNodeId.isEmpty() || link.targetPortId.isEmpty())
        return {};
    const auto edges = document.value("edges").toArray();
    int predecessors = 0;
    for (const auto &value : edges) {
        const auto edge = value.toObject();
        const auto target = edge.value("target").toObject();
        if (target.value("nodeId") != link.targetNodeId) continue;
        if (target.value("portId") == link.targetPortId) return {};
        if (edge.value("kind") == "control") {
            ++predecessors;
            link.sourceNodeId = edge.value("source").toObject().value("nodeId").toString();
        }
    }
    if (predecessors != 1 || link.sourceNodeId.isEmpty() || link.sourceNodeId == link.targetNodeId)
        return {};
    const V2NodeItem *source = nullptr;
    const V2NodeItem::PortVisual *input = nullptr;
    for (auto *item : scene->items()) {
        auto *node = dynamic_cast<V2NodeItem *>(item);
        if (!node || !node->isKnown() || node->isDuplicateId()) continue;
        if (node->nodeId() == link.sourceNodeId) source = node;
        if (node->nodeId() != link.targetNodeId) continue;
        for (const auto &port : node->ports()) {
            if (port.id == link.targetPortId && !port.duplicateId && port.isInput && port.kind == "data")
                input = &port;
        }
    }
    if (!source || !input || input->name.isEmpty() || input->typeId.isEmpty()) return {};
    for (const auto &port : source->ports()) {
        if (!port.isOutput || port.kind != "data" || port.name != input->name || port.typeId != input->typeId)
            continue;
        if (!link.sourcePortId.isEmpty() || port.duplicateId || port.id.isEmpty()) {
            link.sourcePortId.clear();
            break;
        }
        link.sourcePortId = port.id;
    }
    return link;
}

using RouterCards = QVector<QPair<const V2NodeItem *, QRectF>>;

BlueprintV2Router::Request routeRequest(const RouterCards &cards, const V2NodeItem *source,
                                       int output, const V2NodeItem *target, int input,
                                       QPointF pointer = {})
{
    BlueprintV2Router::Request r;
    const auto port = [](const V2NodeItem *node, int index, bool output) {
        BlueprintV2Router::Port result{node->portScenePos(index), node->mapRectToScene(node->rect())};
        result.count = 0;
        const auto &ports = node->ports();
        for (int i = 0; i < ports.size(); ++i) {
            if (!(output ? ports[i].isOutput : ports[i].isInput)) continue;
            if (i == index) result.index = result.count;
            ++result.count;
        }
        return result;
    };
    r.output = port(source, output, true);
    if (target) r.input = port(target, input, false);
    else r.input.anchor = pointer;
    for (const auto &[node, card] : cards)
        if (node != source && node != target) r.obstacles << card;
    return r;
}

QPainterPath wirePath(const QVector<QPointF> &points, const RouterCards &cards = {})
{
    if (points.isEmpty()) return {};
    QPainterPath path(points.first());
    // The convex hull of a forward cubic must be clear of all cards.
    // Adjust the controls so the midpoint stays on the assigned lane.
    const QPointF a = points.first(), b = points.last();
    if (points.size() == 4 && b.x() - a.x() >= 80 && points[1].x() == points[2].x()
        && points[1].y() == a.y() && points[2].y() == b.y()) {
        const qreal lane = points[1].x();
        const qreal controlX = lane + (lane - (a.x() + b.x()) / 2) / 3;
        const QRectF corridor = QRectF(a, b).normalized().adjusted(1, -6, -1, 6);
        if (controlX > a.x() + 14 && controlX < b.x() - 14
            && std::none_of(cards.cbegin(), cards.cend(), [&](const auto &card) {
                return corridor.intersects(card.second);
            })) {
            path.lineTo(a + QPointF(14, 0));
            path.cubicTo(QPointF(controlX, a.y()), QPointF(controlX, b.y()), b - QPointF(14, 0));
            path.lineTo(b);
            return path;
        }
    }
    // Keep the router's lanes and straight port approaches. Each quadratic
    // stays inside its two tangent points' box, including on reverse routes.
    for (int i = 1; i + 1 < points.size(); ++i) {
        const QPointF corner = points[i];
        const QLineF back(corner, points[i - 1]), ahead(corner, points[i + 1]);
        const auto trim = [](qreal length, bool atPort) {
            return qMin(36.0, atPort ? length - 14.0 : length * 0.45);
        };
        const qreal in = trim(back.length(), i == 1);
        const qreal out = trim(ahead.length(), i + 2 == points.size());
        if (in > 1 && out > 1 && QPointF::dotProduct(back.p2() - corner, ahead.p2() - corner) == 0) {
            const auto a = back.pointAt(in / back.length());
            const auto b = ahead.pointAt(out / ahead.length());
            const auto box = QRectF(a, b).normalized().adjusted(-6, -6, 6, 6);
            if (std::none_of(cards.cbegin(), cards.cend(), [&](const auto &card) {
                    return box.intersects(card.second);
                })) {
                path.lineTo(a);
                path.quadTo(corner, b);
                continue;
            }
        }
        path.lineTo(corner);
    }
    path.lineTo(points.last());
    return path;
}

struct AssignedRoutes {
    using Endpoint = QPair<int, int>; // Node source index and port index.
    QHash<QPair<Endpoint, Endpoint>, QVector<QPointF>> edges;
    QVector<QLineF> occupied;
};

class V2EdgeItem final : public QGraphicsLineItem
{
public:
    V2EdgeItem(const QString &edgeId,
               V2NodeItem *sourceNode,
               int sourcePortIndex,
               V2NodeItem *targetNode,
               int targetPortIndex,
               bool isChannel,
               const QString &labelText)
        : m_edgeId(edgeId)
        , m_sourceNode(sourceNode)
        , m_sourcePortIndex(sourcePortIndex)
        , m_targetNode(targetNode)
        , m_targetPortIndex(targetPortIndex)
        , m_isChannel(isChannel)
        , m_labelText(labelText)
    {
        setZValue(-1.0);
        // Never set data(0) on edges — data(0) is reserved exclusively for V2NodeItem sourceIndex.
        if (!m_isChannel) {
            setData(1, m_edgeId);
            setFlag(ItemIsSelectable, true);
            setAcceptHoverEvents(true);
            setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
        } else {
            setAcceptedMouseButtons(Qt::NoButton);
        }
        applyThemeColors();

        const auto endpoint = [](const V2NodeItem *node, int port) {
            return (node->nodeId() + '.' + node->ports().at(port).id).toHtmlEscaped();
        };
        setToolTip(QStringLiteral("<qt>%1<br>%2 → %3</qt>")
                       .arg(labelText.toHtmlEscaped(), endpoint(sourceNode, sourcePortIndex),
                            endpoint(targetNode, targetPortIndex)));

        // Keep the complete ID on hover rather than wrapping a long ID across wires.
        const QFontMetricsF metrics(m_labelFont);
        const qreal width = std::ceil(metrics.horizontalAdvance(labelText)) + 12.0;
        if (width <= 250.0)
            m_labelSize = QSizeF(width, std::ceil(metrics.height()) + 6.0);
    }

    const QString &edgeId() const { return m_edgeId; }
    bool isChannel() const { return m_isChannel; }
    bool hasRoute() const { return !m_route.isEmpty(); }
    bool channelAt(const QPointF &scenePos) const
    {
        return m_isChannel && m_hitPath.contains(mapFromScene(scenePos));
    }

    void applyThemeColors()
    {
        const auto &colors = EditorTheme::colors();
        QPen edgePen(m_isChannel ? colors.accent : colors.edge, 2.0);
        if (m_isChannel) {
            edgePen.setStyle(Qt::DashLine);
        }
        setPen(edgePen);
        update();
    }

    bool updateEndpoints(const RouterCards &cards, AssignedRoutes &routes)
    {
        // The document lists edges before channels. A matching channel follows
        // its edge exactly, even when another wire took the preferred lane.
        const auto key = qMakePair(qMakePair(m_sourceNode->sourceIndex(), m_sourcePortIndex),
                                   qMakePair(m_targetNode->sourceIndex(), m_targetPortIndex));
        QVector<QPointF> points;
        if (m_isChannel && routes.edges.contains(key)) {
            points = routes.edges.value(key);
        } else {
            auto request = routeRequest(cards, m_sourceNode, m_sourcePortIndex, m_targetNode, m_targetPortIndex);
            request.occupied = routes.occupied;
            points = BlueprintV2Router::route(request);
            if (!m_isChannel) routes.edges.insert(key, points);
        }
        prepareGeometryChange();
        setLine(QLineF(m_sourceNode->portScenePos(m_sourcePortIndex), m_targetNode->portScenePos(m_targetPortIndex)));
        m_route = wirePath(points, cards);
        m_labelRect = {};
        m_arrowPolygon.clear();
        m_hitPath = {};
        if (points.size() < 2) {
            setSelected(false);
            update();
            return false;
        }

        const QLineF last(points[points.size() - 2], points.last());
        m_arrowPolygon = arrowPolygonForLine(last);
        QPainterPathStroker stroker;
        stroker.setWidth(EdgeHitWidth);
        stroker.setCapStyle(Qt::RoundCap);
        stroker.setJoinStyle(Qt::RoundJoin);
        m_hitPath = stroker.createStroke(m_route);

        qreal longest = 0;
        for (int i = 1; i < points.size(); ++i) {
            const QLineF segment(points[i - 1], points[i]);
            if (!m_isChannel && i > 1 && i < points.size() - 1) routes.occupied << segment;
            if (segment.dy() != 0) continue;
            if (m_labelSize.isEmpty() || segment.length() <= longest) continue;
            QRectF box(QPointF(), m_labelSize);
            box.moveCenter(segment.center());
            if (!m_hitPath.contains(box.center())) box.moveCenter(m_route.pointAtPercent(0.5));
            const auto padded = box.adjusted(-4, -4, 4, 4);
            if (std::none_of(cards.cbegin(), cards.cend(), [&](const auto &item) {
                    return item.second.intersects(padded);
                })) {
                m_labelRect = box;
                longest = segment.length();
            }
        }
        update();
        return true;
    }

    QRectF boundingRect() const override
    {
        QRectF result = m_route.boundingRect();
        if (!m_hitPath.isEmpty()) {
            result = result.united(m_hitPath.boundingRect());
        }
        if (!m_arrowPolygon.isEmpty()) {
            result = result.united(m_arrowPolygon.boundingRect().adjusted(-2.0, -2.0, 2.0, 2.0));
        }
        if (!m_labelRect.isEmpty())
            result = result.united(m_labelRect.adjusted(-1, -1, 1, 1));
        return result;
    }

    QPainterPath shape() const override
    {
        if (m_isChannel) {
            return QPainterPath();
        }
        QPainterPath result = m_hitPath;
        if (!m_arrowPolygon.isEmpty()) {
            result.addPolygon(m_arrowPolygon);
        }
        return result;
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override
    {
        Q_UNUSED(option);
        Q_UNUSED(widget);

        if (m_route.isEmpty()) {
            return;
        }

        const auto &colors = EditorTheme::colors();
        const bool selected = isSelected() || m_sourceNode->isSelected() || m_targetNode->isSelected();
        QColor strokeColor = selected ? colors.selection
                                      : (m_isChannel || m_hovered ? colors.accent : colors.edge);
        qreal width = selected ? 3.0 : (m_hovered ? 2.5 : 2.0);
        QPen edgePen(strokeColor, width, m_isChannel ? Qt::DashLine : Qt::SolidLine,
                     Qt::RoundCap, Qt::RoundJoin);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(edgePen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(m_route);

        if (!m_arrowPolygon.isEmpty()) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(strokeColor);
            painter->drawPolygon(m_arrowPolygon);
        }
        // The label covers its own stroke but never expands the edge's hit area.
        if (!m_labelRect.isEmpty()
            && QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter->worldTransform()) >= 0.75
            && labelAreaClear()) {
            painter->setPen(selected ? colors.selection : colors.border);
            painter->setBrush(colors.surface);
            painter->drawRoundedRect(m_labelRect, 4, 4);
            painter->setFont(m_labelFont);
            painter->setPen(selected ? colors.selection : colors.textMuted);
            painter->drawText(m_labelRect, Qt::AlignCenter | Qt::TextSingleLine, m_labelText);
        }
        painter->restore();
    }

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = true;
        update();
        QGraphicsLineItem::hoverEnterEvent(event);
    }

    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = false;
        update();
        QGraphicsLineItem::hoverLeaveEvent(event);
    }

private:
    bool labelAreaClear() const
    {
        // Unrelated nodes can cross this line without moving either endpoint.
        // Query just the label's neighbourhood, only for visible, legible labels.
        if (!scene()) return true;
        const auto nearby = scene()->items(m_labelRect, Qt::IntersectsItemBoundingRect);
        for (const auto *item : nearby) {
            if (item == this) continue;
            if (dynamic_cast<const V2NodeItem *>(item)) return false;
            if (const auto *edge = dynamic_cast<const V2EdgeItem *>(item)) {
                if (edge->m_labelRect.intersects(m_labelRect) || edge->m_hitPath.intersects(m_labelRect))
                    return false;
            }
        }
        return true;
    }

    QString m_edgeId;
    V2NodeItem *m_sourceNode = nullptr;
    int m_sourcePortIndex = 0;
    V2NodeItem *m_targetNode = nullptr;
    int m_targetPortIndex = 0;
    bool m_isChannel = false;
    bool m_hovered = false;
    QPainterPath m_route;
    QPainterPath m_hitPath;
    QPolygonF m_arrowPolygon;
    QString m_labelText;
    QFont m_labelFont = QApplication::font();
    QSizeF m_labelSize;
    QRectF m_labelRect;
};

void V2GraphicsScene::reroute()
{
    m_timer.stop();
    RouterCards cards;
    QVector<V2EdgeItem *> edges;
    // Process edges in document order, independent of old paths or selection.
    for (auto *item : items(Qt::AscendingOrder)) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item))
            cards.append({node, node->mapRectToScene(node->rect())});
        else if (auto *edge = dynamic_cast<V2EdgeItem *>(item))
            edges << edge;
    }
    AssignedRoutes routes;
    bool blocked = false;
    for (auto *edge : edges)
        if (!edge->updateEndpoints(cards, routes)) blocked = true;
    m_warning->setVisible(blocked);
}

void V2GraphicsScene::helpEvent(QGraphicsSceneHelpEvent *event)
{
    // Channels have an empty shape so they never capture clicks or hide a
    // selectable edge. Only fall back to their strokes for a tooltip.
    const auto point = event->scenePos();
    if (!itemAt(point, QTransform())) {
        const auto nearby = items(point, Qt::IntersectsItemBoundingRect);
        for (const auto *item : nearby) {
            const auto *edge = dynamic_cast<const V2EdgeItem *>(item);
            if (edge && edge->channelAt(point)) {
                QToolTip::showText(event->screenPos(), edge->toolTip(), event->widget());
                event->accept();
                return;
            }
        }
    }
    QGraphicsScene::helpEvent(event);
}

QVariant V2NodeItem::itemChange(GraphicsItemChange change, const QVariant &value)
{
    if (change == ItemPositionChange && !m_suppressSnap
        && (!m_groupDrag || !m_groupDrag->active)
        && m_gridSnapQuery && m_gridSnapQuery()) {
        return snapToGrid(value.toPointF());
    }
    if (change == ItemPositionHasChanged) {
        if (scene() && !scene()->signalsBlocked())
            static_cast<V2GraphicsScene *>(scene())->scheduleRoutes();
        if (m_positionCallback) {
            m_positionCallback(m_sourceIndex, pos());
        }
    }
    if (change == ItemSelectedHasChanged) {
        for (auto *edge : m_edges)
            edge->update();
    }
    return QGraphicsRectItem::itemChange(change, value);
}

V2NodeItem *nodeItemFrom(QGraphicsItem *item)
{
    for (QGraphicsItem *cursor = item; cursor; cursor = cursor->parentItem()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(cursor)) {
            return node;
        }
    }
    return nullptr;
}

V2EdgeItem *selectableEdgeItemFrom(QGraphicsItem *item)
{
    for (QGraphicsItem *cursor = item; cursor; cursor = cursor->parentItem()) {
        if (auto *edge = dynamic_cast<V2EdgeItem *>(cursor)) {
            return edge->isChannel() ? nullptr : edge;
        }
    }
    return nullptr;
}

bool isInteractiveCanvasItem(QGraphicsItem *item)
{
    return nodeItemFrom(item) != nullptr || selectableEdgeItemFrom(item) != nullptr;
}

class V2GraphicsView final : public QGraphicsView
{
public:
    V2GraphicsView(QGraphicsScene *scene,
                   std::function<void(const QPointF &, double)> prepareZoomCallback,
                   std::function<void()> viewportChangedCallback,
                   std::function<void(const QPoint &, const QPoint &)> contextMenuCallback,
                   std::function<void()> selectAllCallback,
                   std::function<void()> resetViewCallback,
                   std::function<void()> deleteSelectionCallback,
                   std::function<void()> undoCallback,
                   std::function<void()> redoCallback,
                   std::function<void()> cancelPortDragCallback,
                   std::function<bool()> canDropNodeQuery,
                   std::function<void(const QString &, const QPointF &)> dropNodeCallback,
                   QWidget *parent = nullptr)
        : QGraphicsView(scene, parent)
        , m_prepareZoomCallback(std::move(prepareZoomCallback))
        , m_viewportChangedCallback(std::move(viewportChangedCallback))
        , m_contextMenuCallback(std::move(contextMenuCallback))
        , m_selectAllCallback(std::move(selectAllCallback))
        , m_resetViewCallback(std::move(resetViewCallback))
        , m_deleteSelectionCallback(std::move(deleteSelectionCallback))
        , m_undoCallback(std::move(undoCallback))
        , m_redoCallback(std::move(redoCallback))
        , m_cancelPortDragCallback(std::move(cancelPortDragCallback))
        , m_canDropNodeQuery(std::move(canDropNodeQuery))
        , m_dropNodeCallback(std::move(dropNodeCallback))
    {
        setRenderHint(QPainter::Antialiasing);
        setDragMode(QGraphicsView::RubberBandDrag);
        setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
        setResizeAnchor(QGraphicsView::AnchorViewCenter);
        setTransformationAnchor(QGraphicsView::AnchorViewCenter);
        setAcceptDrops(true);
        if (viewport()) {
            viewport()->setAcceptDrops(true);
        }
    }

    void zoomByFactor(qreal factor, const QPoint &viewportAnchor)
    {
        const qreal current = transform().m11();
        if (current <= 0.0 || !std::isfinite(current)) {
            return;
        }
        const qreal target = clampInteractiveZoom(current * factor);
        // Restored layouts can be outside the interactive zoom range. Do not
        // let clamping reverse the requested direction or dirty an unchanged view.
        if (qFuzzyCompare(current, target) || (factor > 1.0 && target < current)
            || (factor < 1.0 && target > current)) {
            return;
        }
        const QPointF anchoredScenePoint = mapToScene(viewportAnchor);
        if (m_prepareZoomCallback) {
            m_prepareZoomCallback(anchoredScenePoint, target);
        }
        setTransform(QTransform::fromScale(target, target));
        const QPoint drift = mapFromScene(anchoredScenePoint) - viewportAnchor;
        if (!drift.isNull()) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + drift.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value() + drift.y());
        }
        if (m_panStarted) {
            m_panAnchor = viewportAnchor;
        }
        if (m_viewportChangedCallback) {
            m_viewportChangedCallback();
        }
    }

protected:
    void scrollContentsBy(int dx, int dy) override
    {
        QGraphicsView::scrollContentsBy(dx, dy);
        // Scrolling the viewport moves its child widgets too. Return the warning to its place.
        if (auto *overlay = viewport()->layout()) {
            overlay->invalidate();
            overlay->activate();
        }
    }

    void dragEnterEvent(QDragEnterEvent *event) override
    {
        if (acceptsNodeDrop(event->mimeData())) {
            event->acceptProposedAction();
            return;
        }
        event->ignore();
    }

    void dragMoveEvent(QDragMoveEvent *event) override
    {
        if (acceptsNodeDrop(event->mimeData())) {
            event->acceptProposedAction();
            return;
        }
        event->ignore();
    }

    void dropEvent(QDropEvent *event) override
    {
        if (!acceptsNodeDrop(event->mimeData())) {
            event->ignore();
            return;
        }
        const QString typeId = QString::fromUtf8(
            event->mimeData()->data(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType))).trimmed();
        if (typeId.isEmpty()) {
            event->ignore();
            return;
        }
        const QPointF scenePos = mapToScene(event->position().toPoint());
        if (m_dropNodeCallback) {
            m_dropNodeCallback(typeId, scenePos);
        }
        event->acceptProposedAction();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        endPan();
        const QPoint position = event->position().toPoint();
        if (event->button() == Qt::RightButton) {
            if (m_cancelPortDragCallback) {
                m_cancelPortDragCallback();
            }
            if (scene()) {
                QGraphicsItem *hit = scene()->itemAt(mapToScene(position), transform());
                QGraphicsItem *target = nodeItemFrom(hit);
                if (!target) {
                    target = selectableEdgeItemFrom(hit);
                }
                if (target && !target->isSelected()) {
                    scene()->clearSelection();
                    target->setSelected(true);
                }
            }
            setFocus(Qt::MouseFocusReason);
            event->accept();
            return;
        }
        if (event->button() == Qt::MiddleButton
            || (event->button() == Qt::LeftButton && m_spaceHeld)) {
            m_panArmed = true;
            m_panButton = event->button();
            m_panAnchor = position;
            viewport()->setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && !rubberBandRequested(event)
            && isEmptyCanvas(position)) {
            m_panArmed = true;
            m_panButton = Qt::LeftButton;
            m_panAnchor = position;
            viewport()->setCursor(Qt::ClosedHandCursor);
            // Forward press with NoDrag so clicking empty canvas still clears selection and focuses.
            const DragMode mode = dragMode();
            setDragMode(NoDrag);
            QGraphicsView::mousePressEvent(event);
            setDragMode(mode);
            return;
        }
        QGraphicsView::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_panArmed || !event->buttons().testFlag(m_panButton)) {
            endPan();
            QGraphicsView::mouseMoveEvent(event);
            return;
        }
        const QPoint position = event->position().toPoint();
        if (!m_panStarted
            && (position - m_panAnchor).manhattanLength() < QApplication::startDragDistance()) {
            event->accept();
            return;
        }
        m_panStarted = true;
        const QPoint delta = position - m_panAnchor;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        m_panAnchor = position;
        if (m_viewportChangedCallback) {
            m_viewportChangedCallback();
        }
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        const bool wasMiddlePan = m_panArmed && m_panButton == Qt::MiddleButton
                                  && event->button() == Qt::MiddleButton;
        endPan();
        if (wasMiddlePan) {
            event->accept();
            return;
        }
        QGraphicsView::mouseReleaseEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (event->angleDelta().y() == 0) {
            QGraphicsView::wheelEvent(event);
            return;
        }
        const qreal factor = event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        zoomByFactor(factor, event->position().toPoint());
        event->accept();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) {
            releaseSpace();
            endPan();
            if (m_cancelPortDragCallback) {
                m_cancelPortDragCallback();
            }
            event->accept();
            return;
        }
        if (event->matches(QKeySequence::Undo)) {
            if (m_undoCallback) {
                m_undoCallback();
            }
            event->accept();
            return;
        }
        const Qt::KeyboardModifiers mods = event->modifiers() & ~Qt::KeypadModifier;
        if (event->matches(QKeySequence::Redo)
            || (mods == (Qt::ControlModifier | Qt::ShiftModifier) && event->key() == Qt::Key_Z)) {
            if (m_redoCallback) {
                m_redoCallback();
            }
            event->accept();
            return;
        }
        if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)
            && mods == Qt::NoModifier) {
            if (m_deleteSelectionCallback) {
                m_deleteSelectionCallback();
            }
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
            m_spaceHeld = true;
            if (!m_panArmed) {
                viewport()->setCursor(Qt::OpenHandCursor);
            }
            event->accept();
            return;
        }
        if (event->matches(QKeySequence::SelectAll)) {
            if (m_selectAllCallback) {
                m_selectAllCallback();
            }
            event->accept();
            return;
        }
        if (event->modifiers() & Qt::ControlModifier) {
            if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
                zoomByFactor(1.15, viewport()->rect().center());
                event->accept();
                return;
            }
            if (event->key() == Qt::Key_Minus) {
                zoomByFactor(1.0 / 1.15, viewport()->rect().center());
                event->accept();
                return;
            }
            if (event->key() == Qt::Key_0) {
                if (m_resetViewCallback) {
                    m_resetViewCallback();
                }
                event->accept();
                return;
            }
        }
        QGraphicsView::keyPressEvent(event);
    }

    void keyReleaseEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
            releaseSpace();
            event->accept();
            return;
        }
        QGraphicsView::keyReleaseEvent(event);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        releaseSpace();
        endPan();
        if (m_cancelPortDragCallback) {
            m_cancelPortDragCallback();
        }
        QGraphicsView::focusOutEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        if (m_contextMenuCallback) {
            m_contextMenuCallback(event->globalPos(), event->pos());
            event->accept();
            return;
        }
        QGraphicsView::contextMenuEvent(event);
    }

private:
    bool acceptsNodeDrop(const QMimeData *mimeData) const
    {
        return mimeData && m_canDropNodeQuery && m_canDropNodeQuery()
               && mimeData->hasFormat(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType));
    }

    static bool rubberBandRequested(QMouseEvent *event)
    {
        return (event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) != 0;
    }

    bool isEmptyCanvas(const QPoint &viewportPosition) const
    {
        if (!scene()) {
            return false;
        }
        return !isInteractiveCanvasItem(scene()->itemAt(mapToScene(viewportPosition), transform()));
    }

    void releaseSpace()
    {
        if (m_spaceHeld && !m_panArmed) {
            viewport()->unsetCursor();
        }
        m_spaceHeld = false;
    }

    void endPan()
    {
        const bool wasPanning = m_panArmed || m_panStarted;
        m_panArmed = false;
        m_panStarted = false;
        m_panButton = Qt::NoButton;
        if (wasPanning) {
            if (m_spaceHeld) {
                viewport()->setCursor(Qt::OpenHandCursor);
            } else {
                viewport()->unsetCursor();
            }
        }
    }

    QPoint m_panAnchor;
    Qt::MouseButton m_panButton = Qt::NoButton;
    bool m_panArmed = false;
    bool m_panStarted = false;
    bool m_spaceHeld = false;
    std::function<void(const QPointF &, double)> m_prepareZoomCallback;
    std::function<void()> m_viewportChangedCallback;
    std::function<void(const QPoint &, const QPoint &)> m_contextMenuCallback;
    std::function<void()> m_selectAllCallback;
    std::function<void()> m_resetViewCallback;
    std::function<void()> m_deleteSelectionCallback;
    std::function<void()> m_undoCallback;
    std::function<void()> m_redoCallback;
    std::function<void()> m_cancelPortDragCallback;
    std::function<bool()> m_canDropNodeQuery;
    std::function<void(const QString &, const QPointF &)> m_dropNodeCallback;
};

} // namespace

BlueprintV2View::BlueprintV2View(QWidget *parent)
    : QWidget(parent)
    , m_groupDrag(std::make_shared<BlueprintV2GroupDragState>())
    , m_portDrag(std::make_unique<BlueprintV2PortDragState>())
{
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(EditorTheme::SpaceSmall);
    m_banner = new QLabel(this);
    m_banner->setObjectName(QStringLiteral("v2ReadOnlyBanner"));
    m_banner->setWordWrap(true);
    m_banner->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_banner->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *bannerRow = new QHBoxLayout;
    bannerRow->addWidget(m_banner, 1);
    auto tool = [this](const char *id, EditorTheme::Icon icon) {
        auto *button = new QToolButton(this);
        button->setObjectName(QString::fromLatin1(id));
        button->setIcon(EditorTheme::icon(icon));
        button->setAutoRaise(true);
        return button;
    };
    m_locateSelection = tool("v2LocateSelection", EditorTheme::Icon::Locate);
    bannerRow->addWidget(m_locateSelection);
    connect(m_locateSelection, &QToolButton::clicked, this, [this] {
        QRectF bounds;
        for (auto *item : m_scene->selectedItems())
            bounds |= item->sceneBoundingRect();
        if (!bounds.isEmpty())
            applyViewportTransform(bounds.center(), viewportZoom(), false);
        m_view->setFocus();
    });
    m_findButton = new QToolButton(this);
    m_findButton->setObjectName(QStringLiteral("v2FindNodeButton"));
    m_findButton->setCheckable(true);
    m_findButton->setIcon(EditorTheme::icon(EditorTheme::Icon::Search));
    bannerRow->addWidget(m_findButton);
    m_fitButton = new QToolButton(this);
    m_fitButton->setObjectName(QStringLiteral("v2FitViewButton"));
    m_fitButton->setIcon(EditorTheme::icon(EditorTheme::Icon::Fit));
    bannerRow->addWidget(m_fitButton);
    layout->addLayout(bannerRow);

    m_findBar = new QWidget(this);
    auto *findRow = new QHBoxLayout(m_findBar);
    findRow->setContentsMargins(0, 0, 0, 0);
    m_findEdit = new QLineEdit(m_findBar);
    m_findEdit->setObjectName(QStringLiteral("v2FindNodeEdit"));
    m_findEdit->setClearButtonEnabled(true);
    findRow->addWidget(m_findEdit, 1);
    m_findStatus = new QLabel(m_findBar);
    m_findStatus->setObjectName(QStringLiteral("v2FindNodeStatus"));
    findRow->addWidget(m_findStatus);
    m_findPrevious = new QToolButton(m_findBar);
    m_findPrevious->setObjectName(QStringLiteral("v2FindPreviousButton"));
    m_findPrevious->setArrowType(Qt::UpArrow);
    findRow->addWidget(m_findPrevious);
    m_findNext = new QToolButton(m_findBar);
    m_findNext->setObjectName(QStringLiteral("v2FindNextButton"));
    m_findNext->setArrowType(Qt::DownArrow);
    findRow->addWidget(m_findNext);
    m_findClose = new QToolButton(m_findBar);
    m_findClose->setObjectName(QStringLiteral("v2FindCloseButton"));
    m_findClose->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
    findRow->addWidget(m_findClose);
    m_findBar->hide();
    layout->addWidget(m_findBar);

    auto *actionsRow = new QHBoxLayout;
    actionsRow->setContentsMargins(0, 0, 0, 0);
    actionsRow->setSpacing(EditorTheme::SpaceMedium);

    m_libraryToggle = new QToolButton(this);
    m_libraryToggle->setObjectName("v2LibraryToggle");
    m_libraryToggle->setCheckable(true);
    m_libraryToggle->setChecked(true);
    m_libraryToggle->setArrowType(Qt::LeftArrow);
    connect(m_libraryToggle, &QToolButton::toggled, this, [this](bool open) {
        m_libraryToggle->setArrowType(open ? Qt::LeftArrow : Qt::RightArrow);
        updateNodeLibraryVisibilityAndState();
    });
    actionsRow->addWidget(m_libraryToggle);
    m_gridSnapCheck = new QCheckBox(tr("Snap to grid"), this);
    m_gridSnapCheck->setObjectName(QStringLiteral("v2GridSnapCheckBox"));
    m_gridSnapCheck->setChecked(m_gridSnapEnabled);
    connect(m_gridSnapCheck, &QCheckBox::toggled, this, &BlueprintV2View::setGridSnapEnabled);
    actionsRow->addWidget(m_gridSnapCheck);

    m_saveLayoutButton = new QPushButton(tr("Save layout"), this);
    m_saveLayoutButton->setObjectName(QStringLiteral("v2SaveLayoutButton"));
    m_saveLayoutButton->setEnabled(false);
    connect(m_saveLayoutButton, &QPushButton::clicked, this, &BlueprintV2View::saveLayoutRequested);
    actionsRow->addWidget(m_saveLayoutButton);

    m_undoButton = new QPushButton(tr("Undo"), this);
    m_undoButton->setObjectName(QStringLiteral("v2UndoButton"));
    m_undoButton->setEnabled(false);
    connect(m_undoButton, &QPushButton::clicked, this, &BlueprintV2View::requestUndo);
    actionsRow->addWidget(m_undoButton);

    m_redoButton = new QPushButton(tr("Redo"), this);
    m_redoButton->setObjectName(QStringLiteral("v2RedoButton"));
    m_redoButton->setEnabled(false);
    connect(m_redoButton, &QPushButton::clicked, this, &BlueprintV2View::requestRedo);
    actionsRow->addWidget(m_redoButton);

    m_undoButton->setIcon(EditorTheme::icon(EditorTheme::Icon::Undo));
    m_redoButton->setIcon(EditorTheme::icon(EditorTheme::Icon::Redo));
    actionsRow->addStretch(1);
    m_zoomOut = tool("v2ZoomOut", EditorTheme::Icon::Minus);
    m_zoomIn = tool("v2ZoomIn", EditorTheme::Icon::Plus);
    m_zoomLabel = new QLabel("100%", this);
    m_zoomLabel->setObjectName("v2ZoomPercent");
    m_zoomLabel->setAlignment(Qt::AlignCenter);
    m_zoomLabel->setMinimumWidth(fontMetrics().horizontalAdvance("999%"));
    actionsRow->addWidget(m_zoomOut);
    actionsRow->addWidget(m_zoomLabel);
    actionsRow->addWidget(m_zoomIn);
    auto zoom = [this](qreal factor) {
        static_cast<V2GraphicsView *>(m_view)->zoomByFactor(factor, m_view->viewport()->rect().center());
        m_view->setFocus();
    };
    connect(m_zoomOut, &QToolButton::clicked, this, [zoom] { zoom(1.0 / 1.15); });
    connect(m_zoomIn, &QToolButton::clicked, this, [zoom] { zoom(1.15); });

    m_editButton = new QPushButton(tr("Edit properties…"), this);
    m_editButton->setObjectName(QStringLiteral("v2EditValuesButton"));
    connect(m_editButton, &QPushButton::clicked, this, &BlueprintV2View::editPropertiesRequested);

    layout->addLayout(actionsRow);

    auto *repairRow = new QHBoxLayout;
    m_missingInputHint = new QLabel(this);
    m_missingInputHint->setObjectName(QStringLiteral("v2MissingInputHint"));
    m_missingInputHint->setTextFormat(Qt::PlainText);
    m_missingInputHint->setWordWrap(true);
    m_locateInputButton = new QPushButton(this);
    m_locateInputButton->setObjectName(QStringLiteral("v2LocateInputButton"));
    m_connectInputButton = new QPushButton(this);
    m_connectInputButton->setObjectName(QStringLiteral("v2ConnectInputButton"));
    repairRow->addWidget(m_missingInputHint, 1);
    repairRow->addWidget(m_locateInputButton);
    repairRow->addWidget(m_connectInputButton);
    layout->addLayout(repairRow);
    connect(m_locateInputButton, &QPushButton::clicked, this, &BlueprintV2View::locateMissingInput);
    connect(m_connectInputButton, &QPushButton::clicked, this, [this] {
        const auto link = m_missingConnection;
        if (!m_busy && m_pendingEdgeIds.isEmpty())
            requestAddEdge(link.sourceNodeId, link.sourcePortId, link.targetNodeId, link.targetPortId);
    });

    m_editorErrorLabel = new QLabel(this);
    m_editorErrorLabel->setObjectName(QStringLiteral("v2EditorError"));
    m_editorErrorLabel->setTextFormat(Qt::PlainText);
    m_editorErrorLabel->setWordWrap(true);
    m_editorErrorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_editorErrorLabel->hide();
    layout->addWidget(m_editorErrorLabel);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("v2OperationStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->hide();
    layout->addWidget(m_status);

    m_layoutStatus = new QLabel(this);
    m_layoutStatus->setObjectName(QStringLiteral("v2LayoutStatus"));
    m_layoutStatus->setWordWrap(true);
    m_layoutStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_layoutStatus->hide();
    layout->addWidget(m_layoutStatus);

    m_mainSplitter = new QSplitter(this);
    layout->addWidget(m_mainSplitter, 1);

    // Left pane: Node Library (shown when a catalog is set or topology editing is enabled).
    m_nodeLibraryPanel = new QWidget(m_mainSplitter);
    m_nodeLibraryPanel->setObjectName(QStringLiteral("v2NodeLibraryPanel"));
    auto *libraryLayout = new QVBoxLayout(m_nodeLibraryPanel);
    libraryLayout->setContentsMargins(0, 0, 0, 0);
    libraryLayout->setSpacing(EditorTheme::SpaceSmall);

    m_libraryTitle = new QLabel(tr("Node Library"), m_nodeLibraryPanel);
    m_libraryTitle->setObjectName(QStringLiteral("v2NodeLibraryTitle"));
    libraryLayout->addWidget(m_libraryTitle);

    m_libraryCategoryCombo = new QComboBox(m_nodeLibraryPanel);
    m_libraryCategoryCombo->setObjectName(QStringLiteral("v2NodeLibraryCategoryCombo"));
    connect(m_libraryCategoryCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        rebuildNodeLibraryTree();
    });
    libraryLayout->addWidget(m_libraryCategoryCombo);

    m_librarySearchEdit = new QLineEdit(m_nodeLibraryPanel);
    m_librarySearchEdit->setObjectName(QStringLiteral("v2NodeLibrarySearchEdit"));
    m_librarySearchEdit->setClearButtonEnabled(true);
    m_librarySearchEdit->installEventFilter(this);
    connect(m_librarySearchEdit, &QLineEdit::textChanged, this, [this](const QString &) {
        rebuildNodeLibraryTree();
    });
    libraryLayout->addWidget(m_librarySearchEdit);

    m_libraryTree = new V2NodeLibraryTree(
        [this] { return isTopologyEditable(); },
        [this](const QString &typeId) { requestCreateNode(typeId); },
        m_nodeLibraryPanel);
    m_libraryTree->setObjectName(QStringLiteral("v2NodeLibraryTree"));
    connect(m_libraryTree, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) {
                if (!item) {
                    return;
                }
                const QString typeId = item->data(0, Qt::UserRole).toString();
                if (!typeId.isEmpty()) {
                    requestCreateNode(typeId);
                }
            });
    connect(m_libraryTree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *, QTreeWidgetItem *) {
                updateNodeLibraryVisibilityAndState();
            });
    libraryLayout->addWidget(m_libraryTree, 1);

    m_libraryGuide = new QLabel(m_nodeLibraryPanel);
    m_libraryGuide->setObjectName("v2LibraryGuide");
    m_libraryGuide->setTextFormat(Qt::PlainText);
    m_libraryGuide->setWordWrap(true);
    libraryLayout->addWidget(m_libraryGuide);
    m_addNodeButton = new QPushButton(tr("Add"), m_nodeLibraryPanel);
    m_addNodeButton->setObjectName(QStringLiteral("v2AddNodeButton"));
    connect(m_addNodeButton, &QPushButton::clicked, this, [this] {
        const QString typeId = selectedLibraryTypeId();
        if (!typeId.isEmpty()) {
            requestCreateNode(typeId);
        }
    });
    // Keep the existing library height when the build dock is expanded.
    auto *libraryActions = new QHBoxLayout;
    libraryActions->setSpacing(EditorTheme::SpaceSmall);
    libraryActions->addWidget(m_addNodeButton, 1);
    m_templateButton = new QPushButton(tr("Templates…"), m_nodeLibraryPanel);
    m_templateButton->setObjectName("v2TemplateButton");
    connect(m_templateButton, &QPushButton::clicked, this, [this] { openTemplateLibrary(); });
    libraryActions->addWidget(m_templateButton);
    libraryLayout->addLayout(libraryActions);
    m_nodeLibraryPanel->hide();

    // Center pane: Interactive Blueprint v2 Canvas.
    auto *warning = new QLabel(this);
    warning->setObjectName(QStringLiteral("v2RoutingWarning"));
    m_scene = new V2GraphicsScene(this, warning);
    m_view = new V2GraphicsView(
        m_scene,
        [this](const QPointF &anchor, double targetZoom) {
            expandSceneRect(&anchor, targetZoom);
        },
        [this] { handleUserViewportChanged(); },
        [this](const QPoint &globalPos, const QPoint &viewportPos) {
            showCanvasContextMenu(globalPos, viewportPos);
        },
        [this] { selectAllNodes(); },
        [this] { resetView(); },
        [this] { requestDeleteSelection(); },
        [this] { requestUndo(); },
        [this] { requestRedo(); },
        [this] { cancelPortDrag(); },
        [this] { return isTopologyEditable(); },
        [this](const QString &typeId, const QPointF &scenePos) {
            requestCreateNode(typeId, scenePos);
        },
        m_mainSplitter);
    m_view->setObjectName(QStringLiteral("v2GraphicsView"));
    connect(m_fitButton, &QToolButton::clicked, this, [this] {
        fitView();
        m_view->setFocus();
    });
    new QShortcut(QKeySequence(Qt::Key_Home), m_view, this, [this] {
        if (m_fitButton->isEnabled()) fitView();
    }, Qt::WidgetShortcut);
    connect(m_findButton, &QToolButton::toggled, this, [this](bool open) {
        m_findBar->setVisible(open);
        if (open) {
            refreshFindMatches();
            m_findEdit->setFocus();
            m_findEdit->selectAll();
        } else {
            m_view->setFocus();
        }
    });
    new QShortcut(QKeySequence::Find, this, this, [this] {
        if (!m_findButton->isEnabled()) return;
        m_findButton->setChecked(true);
        m_findEdit->setFocus();
        m_findEdit->selectAll();
    }, Qt::WidgetWithChildrenShortcut);
    connect(m_findEdit, &QLineEdit::textChanged, this, [this] {
        refreshFindMatches();
        showFindResult(0);
    });
    connect(m_findPrevious, &QToolButton::clicked, this, [this] { showFindResult(-1); });
    connect(m_findNext, &QToolButton::clicked, this, [this] { showFindResult(1); });
    connect(m_findEdit, &QLineEdit::returnPressed, m_findNext, &QToolButton::click);
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
        new QShortcut(QKeySequence(Qt::SHIFT | key), m_findEdit, m_findPrevious, &QToolButton::click, Qt::WidgetShortcut);
    }
    connect(m_findClose, &QToolButton::clicked, m_findButton, &QToolButton::click);
    new QShortcut(QKeySequence(Qt::Key_Escape), m_findBar, m_findClose, &QToolButton::click,
                  Qt::WidgetWithChildrenShortcut);

    // Showing a routing warning must not resize the canvas under a held pointer.
    warning->setParent(m_view->viewport());
    auto *overlay = new QVBoxLayout(m_view->viewport());
    overlay->setSizeConstraint(QLayout::SetNoConstraint);
    overlay->addWidget(warning, 0, Qt::AlignTop | Qt::AlignHCenter);
    m_emptyGuide = new QLabel(m_view->viewport());
    m_emptyGuide->setObjectName("v2EmptyCanvasGuide");
    m_emptyGuide->setAlignment(Qt::AlignCenter);
    m_emptyGuide->setWordWrap(true);
    m_emptyGuide->setAttribute(Qt::WA_TransparentForMouseEvents);
    overlay->addWidget(m_emptyGuide, 1, Qt::AlignCenter);
    m_portDragHint = new QLabel(m_view->viewport());
    m_portDragHint->setObjectName(QStringLiteral("v2PortDragHint"));
    for (auto *hint : {warning, m_portDragHint}) {
        hint->setAttribute(Qt::WA_TransparentForMouseEvents);
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        hint->setAutoFillBackground(true);
        hint->setForegroundRole(QPalette::ToolTipText);
        hint->setBackgroundRole(QPalette::ToolTipBase);
        hint->setFrameShape(QFrame::StyledPanel);
        hint->setMargin(EditorTheme::SpaceSmall);
        hint->hide();
    }

    connect(m_view->horizontalScrollBar(), &QScrollBar::actionTriggered, this, [this](int) {
        handleUserViewportChanged();
    });
    connect(m_view->verticalScrollBar(), &QScrollBar::actionTriggered, this, [this](int) {
        handleUserViewportChanged();
    });

    // Right pane: Properties & Diagnostics.
    m_details = new QSplitter(Qt::Vertical, m_mainSplitter);
    auto *propertiesContainer = new QWidget(m_details);
    auto *propertiesLayout = new QVBoxLayout(propertiesContainer);
    propertiesLayout->setContentsMargins(0, 0, 0, 0);
    propertiesLayout->setSpacing(EditorTheme::SpaceSmall);

    auto *propertiesHeader = new QHBoxLayout;
    propertiesHeader->setContentsMargins(0, 0, 0, 0);
    m_propertiesTitle = new QLabel(tr("Properties"), propertiesContainer);
    m_propertiesTitle->setObjectName(QStringLiteral("v2PropertiesTitle"));
    propertiesHeader->addWidget(m_propertiesTitle);
    propertiesHeader->addStretch(1);
    propertiesHeader->addWidget(m_editButton);
    propertiesLayout->addLayout(propertiesHeader);

    m_developerInfo = new QCheckBox(propertiesContainer);
    m_developerInfo->setObjectName("v2DeveloperInfo");
    propertiesLayout->addWidget(m_developerInfo);
    connect(m_developerInfo, &QCheckBox::toggled, this, &BlueprintV2View::showSelection);
    m_properties = new QPlainTextEdit(propertiesContainer);
    m_properties->setReadOnly(true);
    m_properties->setObjectName(QStringLiteral("v2Properties"));
    propertiesLayout->addWidget(m_properties, 1);

    m_diagnostics = new QPlainTextEdit(m_details);
    m_diagnostics->setReadOnly(true);
    m_diagnostics->setObjectName(QStringLiteral("v2Diagnostics"));

    m_mainSplitter->setCollapsible(1, false);
    m_details->setStretchFactor(0, 3);
    m_details->setStretchFactor(1, 1);
    m_mainSplitter->setStretchFactor(0, 0);
    m_mainSplitter->setStretchFactor(1, 3);
    m_mainSplitter->setStretchFactor(2, 0);
    m_mainSplitter->setSizes({0, 800, 260});

    connect(m_scene, &QGraphicsScene::selectionChanged, this, &BlueprintV2View::showSelection);
    showDocumentControls(false);
    rebuildNodeLibraryCategories();
    retranslateUi();
    updateBannerAndButtons();
    updateNodeLibraryVisibilityAndState();
}

BlueprintV2View::~BlueprintV2View()
{
    disconnect(m_scene, nullptr, this, nullptr);
    clearSceneItems();
}

void BlueprintV2View::showDocumentControls(bool visible)
{
    m_details->setVisible(visible);
    m_locateSelection->setVisible(visible);
    m_zoomIn->setVisible(visible);
    m_zoomOut->setVisible(visible);
    m_zoomLabel->setVisible(visible);
    if (!visible) {
        m_emptyGuide->hide();
        m_libraryToggle->hide();
    }
    m_banner->setVisible(visible);
    m_findButton->setVisible(visible);
    m_fitButton->setVisible(visible);
    m_gridSnapCheck->setVisible(visible);
    m_saveLayoutButton->setVisible(visible);
    m_undoButton->setVisible(visible);
    m_redoButton->setVisible(visible);
    m_editButton->setVisible(visible);
}

bool BlueprintV2View::isTopologyEditable() const
{
    return m_hasDocument && !m_busy && m_hasEditorState && m_topologyEditable;
}

bool BlueprintV2View::canEditProperties() const
{
    return m_hasDocument && !m_busy && (m_writable || (m_hasEditorState && m_topologyEditable));
}

void BlueprintV2View::openDocument(const QJsonObject &reply, const BlueprintV2Layout *savedLayout)
{
    m_findButton->setChecked(false);
    m_findEdit->clear();
    m_missingConnection = {};
    const QSignalBlocker blocker(m_developerInfo);
    m_developerInfo->setChecked(false);
    m_failureDetail.clear();
    m_reply = reply;
    m_hasDocument = true;
    showDocumentControls(true);
    if (isVisible()) layout()->activate();
    m_sessionPositions.clear();
    m_sessionPositionsById.clear();
    m_pendingNodePositions.clear();
    m_pendingNodeIds.clear();
    m_pendingEdgeIds.clear();
    m_pendingSelectNodeId.clear();
    m_templateOffsets.clear();
    ++m_templateEpoch;
    m_layoutDirty = false;
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;

    rebuildScene(/*preservePositions=*/false,
                 /*preserveSelection=*/false,
                 /*preserveViewport=*/false,
                 savedLayout);
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::setReply(const QJsonObject &reply)
{
    m_missingConnection = {};
    if (!m_hasDocument) {
        openDocument(reply, nullptr);
        return;
    }
    m_failureDetail.clear();
    m_reply = reply;
    ++m_templateEpoch;
    const QSet<QString> landedNodeIds = BlueprintV2CanvasHelpers::collectExistingNodeIds(m_reply);
    for (const QString &id : landedNodeIds) {
        m_pendingNodeIds.remove(id);
    }
    const QSet<QString> landedEdgeIds = BlueprintV2CanvasHelpers::collectExistingEdgeIds(m_reply);
    for (const QString &id : landedEdgeIds) {
        m_pendingEdgeIds.remove(id);
    }
    rebuildScene(/*preservePositions=*/true,
                 /*preserveSelection=*/true,
                 /*preserveViewport=*/true,
                 nullptr);
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::refreshPresentation()
{
    retranslateUi();
    if (!m_hasDocument) {
        updateBannerAndButtons();
        updateNodeLibraryVisibilityAndState();
        m_scene->update();
        return;
    }
    rebuildScene(/*preservePositions=*/true,
                 /*preserveSelection=*/true,
                 /*preserveViewport=*/true,
                 nullptr);
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::clearDocument()
{
    cancelPortDrag();
    m_findButton->setChecked(false);
    m_findEdit->clear();
    m_missingConnection = {};
    m_reply = {};
    m_hasDocument = false;
    showDocumentControls(false);
    m_sessionPositions.clear();
    m_sessionPositionsById.clear();
    m_pendingNodePositions.clear();
    m_pendingNodeIds.clear();
    m_pendingEdgeIds.clear();
    m_pendingSelectNodeId.clear();
    m_templateOffsets.clear();
    m_templateRegistry = {};
    ++m_templateEpoch;
    m_catalogNodes.clear();
    m_catalogUnitId.clear();
    m_hasEditorState = false;
    m_topologyEditable = false;
    m_canUndo = false;
    m_canRedo = false;
    m_editorError.clear();
    m_librarySplitterInitialized = false;
    m_layoutDirty = false;
    m_layoutSaveEnabled = false;
    m_generationAvailable = false;
    m_generationHint.clear();
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    clearSceneItems();
    m_properties->clear();
    m_failureDetail.clear();
    m_documentDiagnostics.clear();
    m_diagnostics->clear();
    setOperationStatus({});
    setLayoutStatus({});
    rebuildNodeLibraryCategories();
    updateBannerAndButtons();
    updateNodeLibraryVisibilityAndState();
}

int BlueprintV2View::selectedSourceIndex() const
{
    const QVector<int> indices = selectedSourceIndices();
    return indices.size() == 1 ? indices.constFirst() : -1;
}

QVector<int> BlueprintV2View::selectedSourceIndices() const
{
    QVector<int> indices;
    for (QGraphicsItem *item : m_scene->selectedItems()) {
        if (item->data(0).isValid()) {
            indices.append(item->data(0).toInt());
        }
    }
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

QStringList BlueprintV2View::selectedEdgeIds() const
{
    QStringList ids;
    QSet<QString> seen;
    for (QGraphicsItem *item : m_scene->selectedItems()) {
        if (auto *edge = dynamic_cast<V2EdgeItem *>(item)) {
            if (!edge->isChannel() && edge->hasRoute() && !edge->edgeId().isEmpty() && !seen.contains(edge->edgeId())) {
                seen.insert(edge->edgeId());
                ids.append(edge->edgeId());
            }
        }
    }
    return ids;
}

BlueprintV2Layout BlueprintV2View::exportLayout() const
{
    BlueprintV2Layout layout;
    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();

    QHash<QString, int> idCounts;
    for (int i = 0; i < nodes.size(); ++i) {
        const QString id = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!id.isEmpty()) {
            ++idCounts[id];
        }
    }

    // Only persist unique valid node IDs; ambiguous/duplicate IDs are omitted on disk.
    for (int i = 0; i < nodes.size(); ++i) {
        const QString id = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!isValidPersistableId(id) || idCounts.value(id) != 1) {
            continue;
        }
        const QPointF pos = nodePosition(i);
        if (isFinitePoint(pos)) {
            layout.positions.insert(id, pos);
        }
    }

    const QPointF center = viewportCenter();
    layout.center = isFinitePoint(center) ? center : QPointF(0.0, 0.0);
    const double zoom = viewportZoom();
    layout.zoom = (std::isfinite(zoom) && zoom > 0.0) ? zoom : 1.0;
    return layout;
}

QPointF BlueprintV2View::nodePosition(int sourceIndex) const
{
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            if (node->sourceIndex() == sourceIndex) {
                return node->pos();
            }
        }
    }
    return m_sessionPositions.value(sourceIndex, QPointF(0.0, 0.0));
}

QPointF BlueprintV2View::viewportCenter() const
{
    if (!m_view || !m_view->viewport()) {
        return QPointF(0.0, 0.0);
    }
    const QRect vp = m_view->viewport()->rect();
    if (vp.width() <= 0 || vp.height() <= 0) {
        return (m_pendingViewportRestore && isFinitePoint(m_pendingViewportCenter))
                   ? m_pendingViewportCenter
                   : QPointF(0.0, 0.0);
    }
    return m_view->mapToScene(vp).boundingRect().center();
}

double BlueprintV2View::viewportZoom() const
{
    if (!m_view) {
        return 1.0;
    }
    const double scale = m_view->transform().m11();
    return (std::isfinite(scale) && scale > 0.0) ? scale : 1.0;
}

void BlueprintV2View::setViewportState(const QPointF &center, double zoom)
{
    if (!isFinitePoint(center) || !std::isfinite(zoom) || zoom <= 0.0) {
        return;
    }
    applyViewportTransform(center, clampRestoredZoom(zoom), /*markUserChanged=*/true);
}

void BlueprintV2View::fitView()
{
    applyFitToNodes(/*markUserChanged=*/true);
}

void BlueprintV2View::resetView()
{
    const QRectF bounds = nodesBoundingRect();
    const QPointF targetCenter = bounds.isNull() ? QPointF(0.0, 0.0) : bounds.center();
    applyViewportTransform(targetCenter, 1.0, /*markUserChanged=*/true);
}

void BlueprintV2View::selectAllNodes()
{
    for (QGraphicsItem *item : m_scene->items()) {
        if (item->data(0).isValid() && (item->flags() & QGraphicsItem::ItemIsSelectable)) {
            item->setSelected(true);
        }
    }
}

void BlueprintV2View::setGridSnapEnabled(bool enabled)
{
    if (m_gridSnapEnabled == enabled) {
        return;
    }
    m_gridSnapEnabled = enabled;
    if (m_gridSnapCheck && m_gridSnapCheck->isChecked() != enabled) {
        const QSignalBlocker blocked(m_gridSnapCheck);
        m_gridSnapCheck->setChecked(enabled);
    }
}

void BlueprintV2View::setLayoutModified(bool modified)
{
    if (m_layoutDirty == modified) {
        return;
    }
    m_layoutDirty = modified;
    updateBannerAndButtons();
}

void BlueprintV2View::setLayoutSaveState(bool enabled, bool modified, const QString &status)
{
    m_layoutSaveEnabled = enabled;
    m_layoutDirty = modified;
    setLayoutStatus(status);
    updateBannerAndButtons();
}

void BlueprintV2View::setEditState(bool writable, bool busy, const QString &reason)
{
    m_writable = writable;
    m_busy = busy;
    m_readOnlyReason = reason;
    if (m_busy) {
        cancelPortDrag();
    }
    updateBannerAndButtons();
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::setGenerationCapability(bool available, const QString &hint, const QJsonObject &diagnostic)
{
    m_missingConnection = !available && m_hasDocument
                              ? missingConnection(m_scene, m_reply, diagnostic)
                              : BlueprintV2IncidentEdgeInfo{};
    m_generationAvailable = available;
    m_generationHint = hint;
    updateBannerAndButtons();
}

void BlueprintV2View::setOperationStatus(const QString &text)
{
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

QString BlueprintV2View::operationStatus() const
{
    return m_status->text();
}

void BlueprintV2View::setFailureDetail(const QString &text)
{
    m_failureDetail = text.trimmed();
    showDiagnostics();
}

void BlueprintV2View::showDiagnostics()
{
    m_diagnostics->setPlainText(m_failureDetail.isEmpty() ? m_documentDiagnostics
        : tr("Last failure") + QLatin1Char('\n') + m_failureDetail + QStringLiteral("\n\n") + m_documentDiagnostics);
}

void BlueprintV2View::setLayoutStatus(const QString &text)
{
    m_layoutStatus->setText(text);
    m_layoutStatus->setVisible(!text.isEmpty());
}

void BlueprintV2View::setEditorCatalog(const QJsonArray &nodes, const QString &unitId)
{
    setEditorCatalog(nodes, unitId, {});
}

void BlueprintV2View::setEditorCatalog(const QJsonArray &nodes, const QString &unitId, const QJsonObject &registry)
{
    m_templateRegistry = registry;
    ++m_templateEpoch;
    m_catalogNodes = BlueprintV2CanvasHelpers::parseCatalogNodes(nodes, tr("General"));
    m_catalogUnitId = unitId.trimmed();
    rebuildNodeLibraryCategories();
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::setEditorState(bool editable, bool canUndo, bool canRedo, const QString &error)
{
    m_hasEditorState = true;
    m_topologyEditable = editable;
    m_canUndo = canUndo;
    m_canRedo = canRedo;
    m_editorError = error;

    if (!isTopologyEditable()) {
        cancelPortDrag();
    }
    // While a preview is busy the host may still display the previous error.
    // Only discard reservations once editing resumes with a rejection.
    if (editable && !m_editorError.isEmpty()) {
        m_pendingNodePositions.clear();
        m_pendingNodeIds.clear();
        m_pendingEdgeIds.clear();
        m_templateOffsets.clear();
        m_pendingSelectNodeId.clear();
    }

    updateBannerAndButtons();
    updateNodeLibraryVisibilityAndState();
}

bool BlueprintV2View::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_librarySearchEdit) {
        if (event->type() == QEvent::InputMethod) {
            m_librarySearchComposing = !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
        } else if (event->type() == QEvent::FocusOut) {
            m_librarySearchComposing = false;
        } else if (event->type() == QEvent::KeyPress && !m_librarySearchComposing
                   && !m_singleLibraryMatch.isEmpty() && isLibraryActivation(static_cast<QKeyEvent *>(event))
                   && m_addNodeButton->isEnabled()) {
            requestCreateNode(m_singleLibraryMatch);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void BlueprintV2View::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        refreshPresentation();
    }
}

void BlueprintV2View::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (layout()) {
        layout()->activate();
    }
    if (m_pendingViewportRestore) {
        const QPointF center = m_pendingViewportCenter;
        const double zoom = m_pendingViewportZoom;
        m_pendingViewportRestore = false;
        applyViewportTransform(center, zoom, /*markUserChanged=*/false);
    } else if (m_needsInitialFit) {
        m_needsInitialFit = false;
        applyFitToNodes(/*markUserChanged=*/false);
    }
}

void BlueprintV2View::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // Preserve user pan/zoom and restored viewports across window/splitter resizes.
    // Only perform the deferred initial fit or saved-viewport alignment before any user interaction
    // when the widget first receives a real shown viewport size.
    if (isVisible()) {
        if (m_pendingViewportRestore) {
            const QPointF center = m_pendingViewportCenter;
            const double zoom = m_pendingViewportZoom;
            m_pendingViewportRestore = false;
            applyViewportTransform(center, zoom, /*markUserChanged=*/false);
        } else if (m_needsInitialFit) {
            m_needsInitialFit = false;
            applyFitToNodes(/*markUserChanged=*/false);
        }
    }
}

void BlueprintV2View::clearSceneItems()
{
    cancelPortDrag();
    if (m_groupDrag) {
        m_groupDrag->reset();
    }
    m_suppressLayoutNotifications = true;
    const QSignalBlocker blocked(m_scene);
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            node->clearEdges();
        }
    }
    static_cast<V2GraphicsScene *>(m_scene)->resetRoutes();
    m_scene->clear();
    m_suppressLayoutNotifications = false;
}

void BlueprintV2View::retranslateUi()
{
    static_cast<V2GraphicsScene *>(m_scene)->retranslateWarning();
    m_locateSelection->setToolTip(tr("Center on selection"));
    m_libraryToggle->setToolTip(tr("Show or hide the node library"));
    m_zoomIn->setToolTip(tr("Zoom in"));
    m_zoomOut->setToolTip(tr("Zoom out"));
    m_findButton->setText(tr("Find node"));
    m_findButton->setToolTip(tr("Find a node on the canvas (%1)")
                                 .arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)));
    m_fitButton->setText(tr("Fit View"));
    m_fitButton->setToolTip(tr("Fit all nodes in view (Home)"));
    m_findEdit->setPlaceholderText(tr("Node name, ID or type"));
    m_findEdit->setAccessibleName(m_findButton->text());
    m_findPrevious->setToolTip(tr("Previous match (Shift+Enter)"));
    m_findNext->setToolTip(tr("Next match (Enter)"));
    m_findClose->setToolTip(tr("Close search (Esc)"));
    for (auto *button : {m_findPrevious, m_findNext, m_findClose}) {
        button->setAccessibleName(button->toolTip());
    }
    m_libraryTitle->setText(tr("Node Library"));
    m_librarySearchEdit->setPlaceholderText(tr("Search nodes…"));
    m_librarySearchEdit->setToolTip(tr("Press Enter to add a node when only one match remains."));
    m_addNodeButton->setText(tr("Add"));
    m_addNodeButton->setAccessibleName(tr("Add to Canvas"));
    m_templateButton->setText(tr("Templates…"));
    m_developerInfo->setText(tr("Developer information"));
    m_propertiesTitle->setText(tr("Properties"));
    if (m_libraryCategoryCombo && m_libraryCategoryCombo->count() > 0) {
        const QSignalBlocker blocked(m_libraryCategoryCombo);
        m_libraryCategoryCombo->setItemText(0, tr("All Categories"));
    }
    rebuildNodeLibraryCategories();
}

void BlueprintV2View::rebuildNodeLibraryCategories()
{
    if (!m_libraryCategoryCombo) {
        return;
    }
    const QString previousCategory = m_libraryCategoryCombo->currentData().toString();
    const QSignalBlocker blocked(m_libraryCategoryCombo);
    m_libraryCategoryCombo->clear();
    m_libraryCategoryCombo->addItem(tr("All Categories"), QString());

    const QStringList categories = BlueprintV2CanvasHelpers::catalogCategories(m_catalogNodes);
    int restoredIndex = 0;
    for (const QString &category : categories) {
        m_libraryCategoryCombo->addItem(categoryName(category), category);
        if (category == previousCategory) {
            restoredIndex = m_libraryCategoryCombo->count() - 1;
        }
    }
    m_libraryCategoryCombo->setCurrentIndex(restoredIndex);
    rebuildNodeLibraryTree();
}

void BlueprintV2View::rebuildNodeLibraryTree()
{
    if (!m_libraryTree) {
        return;
    }
    const QString previousTypeId = selectedLibraryTypeId();
    const QString categoryFilter = m_libraryCategoryCombo ? m_libraryCategoryCombo->currentData().toString()
                                                          : QString();
    const QString searchText = m_librarySearchEdit ? m_librarySearchEdit->text() : QString();
    auto searchable = m_catalogNodes;
    for (auto &entry : searchable)
        if (!nodeRoleName(entry.typeId).isEmpty())
            entry.displayName += QLatin1Char(' ') + libraryName(entry);
    const auto filtered = BlueprintV2CanvasHelpers::filterCatalogNodes(searchable, categoryFilter, searchText);
    m_singleLibraryMatch = !searchText.trimmed().isEmpty() && filtered.size() == 1
                               ? filtered.constFirst().typeId : QString();

    const QSignalBlocker blocked(m_libraryTree);
    m_libraryTree->clear();

    if (filtered.isEmpty()) {
        auto *placeholder = new QTreeWidgetItem(m_libraryTree);
        placeholder->setText(0, m_catalogNodes.isEmpty() ? tr("No node types available")
                                                         : tr("No matching nodes"));
        placeholder->setFlags(Qt::NoItemFlags);
        updateNodeLibraryVisibilityAndState();
        return;
    }

    QHash<QString, QTreeWidgetItem *> categoryItems;
    QTreeWidgetItem *itemToSelect = nullptr;
    for (const BlueprintV2CatalogNode &node : filtered) {
        QTreeWidgetItem *group = categoryItems.value(node.category, nullptr);
        if (!group) {
            group = new QTreeWidgetItem(m_libraryTree);
            group->setText(0, categoryName(node.category));
            group->setFlags(Qt::ItemIsEnabled);
            group->setExpanded(true);
            categoryItems.insert(node.category, group);
        }
        auto *leaf = new QTreeWidgetItem(group);
        leaf->setText(0, libraryName(node));
        leaf->setData(0, Qt::UserRole, node.typeId);
        leaf->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        leaf->setToolTip(0, libraryHint(node.typeId));
        if (node.typeId == previousTypeId || node.typeId == m_singleLibraryMatch) {
            itemToSelect = leaf;
        }
    }

    if (itemToSelect) {
        m_libraryTree->setCurrentItem(itemToSelect);
    }
    updateNodeLibraryVisibilityAndState();
}

void BlueprintV2View::updateNodeLibraryVisibilityAndState()
{
    if (!m_nodeLibraryPanel) {
        return;
    }
    const bool available = !m_catalogNodes.isEmpty() || (m_hasEditorState && m_topologyEditable);
    m_libraryToggle->setVisible(available && m_hasDocument);
    const QString typeId = selectedLibraryTypeId();
    m_libraryGuide->setText(libraryHint(typeId));
    const bool shouldShow = available && m_libraryToggle->isChecked();
    const bool wasVisible = m_nodeLibraryPanel->isVisibleTo(this);
    m_nodeLibraryPanel->setVisible(shouldShow);
    if (shouldShow && (!wasVisible || !m_librarySplitterInitialized) && m_mainSplitter) {
        const int total = std::max(m_mainSplitter->width(), 1060);
        const int libWidth = std::clamp(total / 5, 180, 220);
        const int detailsWidth = std::clamp(total / 4, 220, 280);
        const int canvasWidth = std::max(total - libWidth - detailsWidth, 620);
        m_mainSplitter->setSizes({libWidth, canvasWidth, detailsWidth});
        m_librarySplitterInitialized = true;
    } else if (!shouldShow && wasVisible && m_mainSplitter) {
        m_mainSplitter->setSizes({0, 800, 260});
    }

    const bool editable = isTopologyEditable();
    const bool hasUnit = !BlueprintV2CanvasHelpers::resolveSingleUnitId(m_reply, m_catalogUnitId).isEmpty();
    if (m_libraryTree) {
        m_libraryTree->setDragEnabled(editable && hasUnit);
    }
    if (m_templateButton) {
        const bool ready = editable && hasUnit && !m_catalogNodes.isEmpty() && !m_templateRegistry.isEmpty();
        m_templateButton->setEnabled(ready);
        m_templateButton->setToolTip(ready ? tr("Save a selection, find or insert a template.")
                                           : tr("Wait for a trusted node library and an editable single-unit project."));
    }
    if (m_addNodeButton) {
        m_addNodeButton->setEnabled(editable && hasUnit && !typeId.isEmpty());
        const auto *firstGroup = m_libraryTree->topLevelItem(0);
        QString hint;
        if (m_busy)
            hint = tr("Wait for the current operation to finish.");
        else if (!editable)
            hint = tr("This blueprint does not allow adding nodes.");
        else if (!hasUnit)
            hint = tr("Choose a project with a single editable unit.");
        else if (m_catalogNodes.isEmpty())
            hint = tr("No node types available");
        else if (!firstGroup || firstGroup->childCount() == 0)
            hint = tr("Clear the search or choose another category.");
        else if (typeId.isEmpty())
            hint = tr("Select a node type in the library first.");
        else
            hint = tr("Add the selected node to the canvas.");
        m_addNodeButton->setToolTip(hint);
        m_addNodeButton->setAccessibleDescription(hint);
    }
}

QString BlueprintV2View::selectedLibraryTypeId() const
{
    if (!m_libraryTree) {
        return {};
    }
    QTreeWidgetItem *item = m_libraryTree->currentItem();
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}

void BlueprintV2View::updateZoomLabel()
{
    m_zoomLabel->setText(QString::number(qRound(viewportZoom() * 100)) + QLatin1Char('%'));
}

void BlueprintV2View::updateBannerAndButtons()
{
    updateZoomLabel();
    m_emptyGuide->setVisible(m_hasDocument && m_reply["nodes"].toArray().isEmpty() && isTopologyEditable());
    m_emptyGuide->setText(tr("Add your first node\nDrag a node from the library or right-click the canvas."));
    QString bannerText;
    QString bannerTip;
    const bool effectiveWritable = m_writable || (m_hasEditorState && m_topologyEditable);
    if (!m_hasDocument) {
        bannerText = tr("No project open");
        bannerTip = tr("Create a project (Ctrl+N) or open a project (Ctrl+O).");
    } else if (effectiveWritable) {
        if (m_generationAvailable) {
            bannerText = tr("Blueprint — Editing · Qt runtime compiled · Build and export available");
            bannerTip = bannerText;
        } else {
            bannerText = tr("Blueprint — Editing · Generation, build and export unavailable");
            bannerTip = bannerText;
        }
    } else {
        if (m_generationAvailable) {
            bannerText = tr("Blueprint — Read-only · Qt runtime compiled")
                         + (m_readOnlyReason.isEmpty() ? QString()
                                                       : QStringLiteral(" · ") + m_readOnlyReason);
            bannerTip = tr("Blueprint — Read-only · Saving unavailable · Qt runtime compiled · Build and export available");
        } else {
            bannerText = tr("Blueprint — Read-only")
                         + (m_readOnlyReason.isEmpty() ? QString()
                                                       : QStringLiteral(" · ") + m_readOnlyReason);
            bannerTip = tr("Blueprint — Read-only · Generation, saving, build and export unavailable");
        }
    }
    if (!m_generationAvailable && !m_generationHint.isEmpty()) {
        bannerTip += QLatin1Char('\n') + m_generationHint;
    }
    m_banner->setText(bannerText);
    m_banner->setToolTip(bannerTip);
    m_findButton->setEnabled(m_hasDocument);
    m_fitButton->setEnabled(m_hasDocument && !m_reply.value(QStringLiteral("nodes")).toArray().isEmpty());
    const auto &link = m_missingConnection;
    const bool missing = !link.targetPortId.isEmpty();
    m_missingInputHint->setVisible(missing);
    m_locateInputButton->setVisible(missing);
    m_locateInputButton->setEnabled(!m_busy && missing);
    m_connectInputButton->setVisible(missing && !link.sourcePortId.isEmpty() && isTopologyEditable());
    if (missing) {
        m_locateInputButton->setText(tr("Locate input"));
        m_connectInputButton->setText(tr("Connect ports"));
        m_missingInputHint->setText(link.sourcePortId.isEmpty()
            ? tr("Input %1.%2 is unconnected. Check for a matching output on %3.")
                  .arg(link.targetNodeId, link.targetPortId, link.sourceNodeId)
            : tr("Input %1.%2 is unconnected. Connect it to %3.%4.")
                  .arg(link.targetNodeId, link.targetPortId, link.sourceNodeId, link.sourcePortId));
    }
    m_editButton->setText(tr("Edit properties…"));
    m_editButton->setEnabled(canEditProperties());


    if (m_undoButton) {
        m_undoButton->setText(tr("Undo"));
        m_undoButton->setToolTip(tr("Undo (Ctrl+Z)"));
        m_undoButton->setEnabled(m_hasDocument && !m_busy && m_canUndo);
    }
    if (m_redoButton) {
        m_redoButton->setText(tr("Redo"));
        m_redoButton->setToolTip(tr("Redo (Ctrl+Y / Ctrl+Shift+Z)"));
        m_redoButton->setEnabled(m_hasDocument && !m_busy && m_canRedo);
    }

    if (m_editorErrorLabel) {
        m_editorErrorLabel->setText(m_editorError);
        m_editorErrorLabel->setVisible(!m_editorError.isEmpty());
    }

    m_gridSnapCheck->setText(tr("Snap to grid"));
    m_gridSnapCheck->setToolTip(
        tr("Snap dragged nodes to the %1 px grid").arg(static_cast<int>(GridStep)));

    m_saveLayoutButton->setText(m_layoutDirty ? tr("Save layout *") : tr("Save layout"));
    m_saveLayoutButton->setEnabled(m_layoutSaveEnabled && !m_busy);
    m_saveLayoutButton->setToolTip(
        m_layoutSaveEnabled
            ? tr("Save external Blueprint node positions and viewport (does not modify blueprint.json)")
            : tr("Layout saving is disabled until the Blueprint project is reopened"));
}

void BlueprintV2View::refreshFindMatches()
{
    m_findMatches.clear();
    const auto query = m_findEdit->text().trimmed();
    if (!query.isEmpty() && m_findButton->isChecked()) {
        // Source order is stable across repaints and distinguishes duplicate IDs.
        const auto nodes = m_reply.value(QStringLiteral("nodes")).toArray();
        for (int i = 0; i < nodes.size(); ++i) {
            const auto node = nodes.at(i).toObject();
            const auto properties = node.value("data").toObject().value("properties").toObject();
            if (cardTitle(node).contains(query, Qt::CaseInsensitive)
                || properties.value("name").toString().contains(query, Qt::CaseInsensitive)
                || node.value("nodeId").toString().contains(query, Qt::CaseInsensitive)
                || node.value("typeId").toString().contains(query, Qt::CaseInsensitive)
                || node.value("title").toString().contains(query, Qt::CaseInsensitive)) {
                m_findMatches.append(i);
            }
        }
    }
    updateFindStatus(selectedSourceIndex());
}

void BlueprintV2View::updateFindStatus(int selectedIndex)
{
    const bool found = !m_findMatches.isEmpty();
    m_findPrevious->setEnabled(found);
    m_findNext->setEnabled(found);
    if (found) {
        m_findStatus->setText(tr("%1 / %2").arg(m_findMatches.indexOf(selectedIndex) + 1).arg(m_findMatches.size()));
    } else {
        m_findStatus->setText(m_findEdit->text().trimmed().isEmpty() ? QString() : tr("No matches"));
    }
}

void BlueprintV2View::showFindResult(int direction)
{
    const int count = m_findMatches.size();
    if (!count) return;
    const int current = m_findMatches.indexOf(selectedSourceIndex());
    const int next = direction == 0 || current < 0
                         ? (direction < 0 ? count - 1 : 0)
                         : (current + direction + count) % count;
    for (auto *item : m_scene->items()) {
        auto *node = dynamic_cast<V2NodeItem *>(item);
        if (!node || node->sourceIndex() != m_findMatches.at(next)) continue;
        {
            const QSignalBlocker block(m_scene);
            m_scene->clearSelection();
            node->setSelected(true);
        }
        // Browsing results shouldn't prompt users to save their layout.
        applyViewportTransform(node->sceneBoundingRect().center(), viewportZoom(), /*markUserChanged=*/false);
        showSelection();
        return;
    }
}

QString BlueprintV2View::selectedNodeType() const
{
    const auto nodes = m_reply["nodes"].toArray();
    const int index = selectedSourceIndex();
    return index >= 0 && index < nodes.size() ? nodes.at(index).toObject()["typeId"].toString() : QString();
}

void BlueprintV2View::showSelection()
{
    m_locateSelection->setEnabled(!m_scene->selectedItems().isEmpty());
    m_diagnostics->setVisible(m_developerInfo->isChecked());
    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();
    const QVector<int> indices = selectedSourceIndices();
    if (m_findButton->isChecked()) {
        updateFindStatus(indices.size() == 1 ? indices.constFirst() : -1);
    }
    const QStringList edgeIds = selectedEdgeIds();
    if (indices.size() == 1) {
        const int index = indices.constFirst();
        if (index >= 0 && index < nodes.size()) {
            const auto node = nodes.at(index).toObject();
            const auto data = node["data"].toObject();
            QStringList lines{nodeName(node), nodeDescription(node)};
            if (node["kind"] != "known") {
                lines << tr("Unknown node · read-only");
                for (const auto &reason : node["reasonCodes"].toArray())
                    lines << reason.toString();
            }
            const auto properties = data["properties"].toObject();
            for (auto it = properties.begin(); it != properties.end(); ++it) {
                if ((it.key() == "name" || it.key() == "description"
                     || (it.key() == "label" && it.value().toString() == nodeName(node))) && it.value().isString())
                    continue;
                if (!it.value().isArray() && !it.value().isObject())
                    lines << it.key() + QStringLiteral(" · ") + it.value().toVariant().toString();
            }
            lines << QString();
            for (const auto &value : data["ports"].toArray()) {
                const auto port = value.toObject();
                lines << portCaption(port["kind"].toString(), port["direction"] == "out", port["name"].toString());
            }
            if (m_developerInfo->isChecked()) {
                lines << QString::fromUtf8(QJsonDocument(node).toJson(QJsonDocument::Indented))
                      << m_reply["sourceText"].toString();
            }
            m_properties->setPlainText(lines.join(QLatin1Char('\n')));
            emit selectionChanged();
            return;
        }
    }
    if (indices.size() > 1) {
        m_properties->setPlainText(tr("%1 nodes selected").arg(indices.size()));
        emit selectionChanged();
        return;
    }
    if (!edgeIds.isEmpty()) {
        const QJsonArray docEdges = m_reply.value(QStringLiteral("document"))
                                        .toObject()
                                        .value(QStringLiteral("edges"))
                                        .toArray();
        if (edgeIds.size() == 1 && !m_developerInfo->isChecked()) {
            const auto endpointName = [&](const QJsonObject &endpoint) {
                for (const auto &value : nodes) {
                    const auto node = value.toObject();
                    if (node["nodeId"] != endpoint["nodeId"]) continue;
                    for (const auto &entry : node["data"].toObject()["ports"].toArray()) {
                        const auto port = entry.toObject();
                        if (port["id"] == endpoint["portId"])
                            return nodeName(node) + QStringLiteral(" · ") + port["name"].toString();
                    }
                }
                return tr("Unavailable endpoint");
            };
            for (const auto &value : docEdges) {
                const auto edge = value.toObject();
                if (edge["id"].toString() != edgeIds.constFirst()) continue;
                const auto purpose = edge["kind"] == "control"
                    ? tr("Execution flow · runs the next node")
                    : tr("Data flow · passes a value to the next input");
                m_properties->setPlainText(purpose + QStringLiteral("\n\n")
                    + tr("From %1").arg(endpointName(edge["source"].toObject())) + QLatin1Char('\n')
                    + tr("To %1").arg(endpointName(edge["target"].toObject())));
                emit selectionChanged();
                return;
            }
        }
        if (edgeIds.size() == 1 && m_developerInfo->isChecked()) {
            for (const QJsonValue &value : docEdges) {
                if (value.toObject().value(QStringLiteral("id")).toString() == edgeIds.constFirst()) {
                    m_properties->setPlainText(
                        tr("Edge: %1\nRead-only snapshot\n").arg(edgeIds.constFirst())
                        + QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented)));
                    emit selectionChanged();
                    return;
                }
            }
        }
        m_properties->setPlainText(m_developerInfo->isChecked()
            ? tr("%1 edges selected: %2").arg(edgeIds.size()).arg(edgeIds.join(QStringLiteral(", ")))
            : tr("%1 nodes · %2 connections").arg(0).arg(edgeIds.size()));
        emit selectionChanged();
        return;
    }
    const auto edgeCount = m_reply["document"].toObject()["edges"].toArray().size();
    m_properties->setPlainText(tr("%1 nodes · %2 connections").arg(nodes.size()).arg(edgeCount)
        + QStringLiteral("\n\n") + tr("Select a node or connection to inspect it.")
        + (canEditProperties() ? QStringLiteral("\n\n") + tr("Double-click a node to edit it. Drag from a right output to a left input.") : QString()));
    emit selectionChanged();
}

void BlueprintV2View::requestCreateNode(const QString &typeId, std::optional<QPointF> scenePos)
{
    if (!isTopologyEditable() || typeId.trimmed().isEmpty()) {
        return;
    }
    const QString unitId = BlueprintV2CanvasHelpers::resolveSingleUnitId(m_reply, m_catalogUnitId);
    if (unitId.isEmpty()) {
        return;
    }
    QSet<QString> existingIds = BlueprintV2CanvasHelpers::collectExistingNodeIds(m_reply);
    existingIds.unite(m_pendingNodeIds);
    // Undo can still restore a removed template copy and its per-ID positions.
    existingIds.unite(QSet<QString>(m_sessionPositionsById.keyBegin(), m_sessionPositionsById.keyEnd()));
    const QString nodeId = BlueprintV2CanvasHelpers::generateNextNodeId(typeId, existingIds);
    if (scenePos) {
        if (!isFinitePoint(*scenePos)) scenePos = QPointF();
        if (m_gridSnapEnabled) scenePos = snapToGrid(*scenePos);
    }
    m_pendingNodeIds.insert(nodeId);
    m_pendingNodePositions.insert(nodeId, scenePos);
    m_pendingSelectNodeId = nodeId;

    const QJsonArray edits{
        BlueprintV2CanvasHelpers::makeAddNodeEdit(nodeId, typeId.trimmed(), unitId),
    };
    emit topologyRequested(edits);
}

void BlueprintV2View::openTemplateLibrary(const QString &storageDirectory, bool saveSelection)
{
    if (!isTopologyEditable() || !m_templateButton->isEnabled()
        || !m_pendingNodeIds.isEmpty() || !m_pendingEdgeIds.isEmpty()) return;
    const auto epoch = m_templateEpoch;
    NodeTemplates::Context context{m_reply, m_templateRegistry, {},
                                   QSet<QString>(m_sessionPositionsById.keyBegin(), m_sessionPositionsById.keyEnd())};
    for (const auto &item : std::as_const(m_catalogNodes)) context.catalog.insert(item.typeId);
    NodeTemplateDialog dialog(context, selectedSourceIndices(), exportLayout().positions, this, storageDirectory);
    if (saveSelection) QTimer::singleShot(0, &dialog, &NodeTemplateDialog::saveSelection);
    if (dialog.exec() != QDialog::Accepted) return;
    if (!isTopologyEditable() || epoch != m_templateEpoch
        || !m_pendingNodeIds.isEmpty() || !m_pendingEdgeIds.isEmpty()) {
        setOperationStatus(tr("The blueprint or its node library changed. Reopen the template before inserting."));
        return;
    }
    const auto plan = dialog.plan();
    if (plan.edits.isEmpty()) return;
    m_templateOffsets = plan.offsets;
    for (const auto &value : plan.edits) {
        const auto edit = value.toObject();
        if (edit["kind"] == "add-node") {
            const auto id = edit["nodeId"].toString();
            m_pendingNodeIds.insert(id);
            m_pendingNodePositions.insert(id, std::nullopt);
            if (m_pendingSelectNodeId.isEmpty()) m_pendingSelectNodeId = id;
        } else if (edit["kind"] == "add-edge") {
            m_pendingEdgeIds.insert(edit["edgeId"].toString());
        }
    }
    emit topologyRequested(plan.edits);
}

void BlueprintV2View::requestDeleteSelection()
{
    if (!isTopologyEditable()) {
        return;
    }
    // A Delete key press can arrive before the drag timer updates the selection.
    static_cast<V2GraphicsScene *>(m_scene)->flushPendingRoutes();
    const BlueprintV2DeletePlan plan = BlueprintV2CanvasHelpers::buildDeletePlan(
        m_reply, selectedSourceIndices(), selectedEdgeIds());
    if (plan.edits.isEmpty()) {
        return;
    }

    const auto edgeCount = plan.incidentEdges.size() + plan.standaloneEdges.size();
    if (!plan.deletedNodeIds.isEmpty() && edgeCount > 0) {
        QStringList edgeLines;
        const auto appendGroup = [&](const QString &heading, const QVector<BlueprintV2IncidentEdgeInfo> &edges) {
            if (edges.isEmpty()) {
                return;
            }
            edgeLines.append(heading.arg(edges.size()));
            for (const auto &edge : edges) {
                edgeLines.append(QStringLiteral("• %1 (%2.%3 → %4.%5)")
                                     .arg(edge.edgeId, edge.sourceNodeId, edge.sourcePortId,
                                          edge.targetNodeId, edge.targetPortId));
            }
        };
        appendGroup(tr("Connected to selected nodes (%1)"), plan.incidentEdges);
        appendGroup(tr("Selected separately (%1)"), plan.standaloneEdges);

        QMessageBox box(QMessageBox::Warning,
                        tr("Confirm Node Deletion"),
                        tr("Delete the selected nodes (%1) and all listed edges (%2)?")
                            .arg(plan.deletedNodeIds.size()).arg(edgeCount),
                        QMessageBox::NoButton,
                        this);
        box.setObjectName(QStringLiteral("v2DeleteIncidentEdgesDialog"));
        box.setTextFormat(Qt::PlainText);
        box.setInformativeText(edgeLines.join(QLatin1Char('\n')));
        QPushButton *deleteButton = box.addButton(tr("Delete"), QMessageBox::AcceptRole);
        deleteButton->setObjectName(QStringLiteral("v2ConfirmDeleteButton"));
        QPushButton *cancelButton = box.addButton(QMessageBox::Cancel);
        cancelButton->setText(tr("Cancel"));
        box.setDefaultButton(cancelButton);
        box.exec();
        if (box.clickedButton() != deleteButton) {
            return;
        }
    }

    emit topologyRequested(plan.edits);
}

void BlueprintV2View::requestUndo()
{
    if (m_hasDocument && !m_busy && m_canUndo) {
        cancelPortDrag();
        emit undoRequested();
    }
}

void BlueprintV2View::requestRedo()
{
    if (m_hasDocument && !m_busy && m_canRedo) {
        cancelPortDrag();
        emit redoRequested();
    }
}

void BlueprintV2View::requestEditPropertiesForNode(int sourceIndex)
{
    if (!canEditProperties()) {
        return;
    }
    if (selectedSourceIndex() != sourceIndex) {
        m_scene->clearSelection();
        for (QGraphicsItem *item : m_scene->items()) {
            if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
                if (node->sourceIndex() == sourceIndex) {
                    node->setSelected(true);
                    break;
                }
            }
        }
    }
    emit editPropertiesRequested();
}

void BlueprintV2View::locateMissingInput()
{
    if (m_busy || m_missingConnection.targetPortId.isEmpty()) return;
    for (auto *item : m_scene->items()) {
        auto *node = dynamic_cast<V2NodeItem *>(item);
        if (!node || node->nodeId() != m_missingConnection.targetNodeId) continue;
        for (int i = 0; i < node->ports().size(); ++i) {
            if (node->ports().at(i).id != m_missingConnection.targetPortId) continue;
            const QPointF position = node->portScenePos(i);
            {
                const QSignalBlocker block(m_scene);
                m_scene->clearSelection();
                node->setSelected(true);
            }
            applyViewportTransform(position, viewportZoom(), /*markUserChanged=*/true);
            showSelection();
            return;
        }
    }
}

void BlueprintV2View::beginPortDrag(int sourceNodeIndex, int sourcePortIndex)
{
    if (!isTopologyEditable()) {
        return;
    }
    V2NodeItem *sourceNode = nullptr;
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            if (node->sourceIndex() == sourceNodeIndex) {
                sourceNode = node;
                break;
            }
        }
    }
    if (!sourceNode || sourceNode->isDuplicateId() || sourceNode->nodeId().isEmpty()) {
        return;
    }
    const auto &ports = sourceNode->ports();
    if (sourcePortIndex < 0 || sourcePortIndex >= ports.size()) {
        return;
    }
    const auto &port = ports.at(sourcePortIndex);
    if (!port.isOutput || port.duplicateId || port.id.isEmpty()) {
        return;
    }

    if (m_portDrag && m_portDrag->active) {
        cancelPortDrag();
    }

    sourceNode->setPortDragActive(true);
    m_portDrag->active = true;
    m_portDrag->sourceNodeIndex = sourceNodeIndex;
    m_portDrag->sourcePortIndex = sourcePortIndex;
    m_portDrag->sourceNodeId = sourceNode->nodeId();
    m_portDrag->sourcePortId = port.id;
    m_portDrag->sourceNode = sourceNode;

    const auto &colors = EditorTheme::colors();
    auto *preview = new QGraphicsPathItem;
    preview->setPen(QPen(colors.accent, 2.5, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    preview->setZValue(2.0);
    preview->setAcceptedMouseButtons(Qt::NoButton);
    // Keep data(0) unset so node queries never confuse preview with a node.
    preview->setData(1, QStringLiteral("v2PortDragPreview"));
    m_scene->addItem(preview);
    m_portDrag->previewItem = preview;

    sourceNode->setActiveSourcePort(sourcePortIndex);
    const PortDragContext context(m_reply.value(QStringLiteral("document")).toObject(), sourceNode->nodeId(),
                                  port.kind == QStringLiteral("control"));
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            if (node->showPortSuggestions(*sourceNode, port, context)) {
                m_portDrag->hasSuggestedInputs = true;
            }
        }
    }

    updatePortDrag(sourceNode->portScenePos(sourcePortIndex));
}

void BlueprintV2View::updatePortDrag(const QPointF &scenePos)
{
    if (!m_portDrag || !m_portDrag->active || !m_portDrag->sourceNode || !m_portDrag->previewItem) {
        return;
    }

    V2NodeItem *targetNode = nullptr;
    int targetPortIndex = -1;
    bool overAnotherOutput = false;
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            const auto position = node->mapFromScene(scenePos);
            const int hitPort = node->inputPortAt(position);
            if (hitPort >= 0) {
                targetNode = node;
                targetPortIndex = hitPort;
                break;
            }
            const int output = node->outputPortAt(position);
            if (output >= 0 && (node != m_portDrag->sourceNode || output != m_portDrag->sourcePortIndex)) {
                overAnotherOutput = true;
            }
        }
    }

    if (m_portDrag->hoveredTargetNode != targetNode
        || m_portDrag->hoveredTargetPortIndex != targetPortIndex) {
        if (m_portDrag->hoveredTargetNode) {
            m_portDrag->hoveredTargetNode->setHighlightedInputPort(-1);
        }
        m_portDrag->hoveredTargetNode = targetNode;
        m_portDrag->hoveredTargetPortIndex = targetPortIndex;
        if (targetNode) {
            targetNode->setHighlightedInputPort(targetPortIndex);
        }
    }

    QString hint;
    if (targetNode) {
        const QString warning = targetNode->dragWarning(targetPortIndex);
        if (!warning.isEmpty()) hint = warning + QLatin1Char('\n');
        hint += tr("Release to check this connection.");
    } else if (overAnotherOutput) {
        hint = tr("This is an output. Drag to an input on the left.");
    } else {
        hint = m_portDrag->hasSuggestedInputs
                   ? tr("Highlighted inputs are suggestions. Esc cancels.")
                   : tr("No suggested inputs. Drop on an input to check. Esc cancels.");
    }
    RouterCards cards;
    for (auto *item : m_scene->items())
        if (auto *node = dynamic_cast<V2NodeItem *>(item))
            cards.append({node, node->mapRectToScene(node->rect())});
    const auto request = routeRequest(cards, m_portDrag->sourceNode, m_portDrag->sourcePortIndex,
                                      targetNode, targetPortIndex, scenePos);
    auto path = wirePath(BlueprintV2Router::route(request), cards);
    if (path.isEmpty()) {
        // A pointer inside a card has no obstacle-free path. Keep the gesture
        // visible without relaxing the routing rules for committed connections.
        path = wirePath({request.output.anchor, request.input.anchor});
        if (targetNode) hint = tr("A connection is blocked. Move overlapping cards apart.");
    }
    const QSize viewport = m_view->viewport()->size();
    const int width = std::min(320, viewport.width());
    if (m_portDragHint->text() != hint || m_portDragHint->maximumWidth() != width) {
        m_portDragHint->setMaximumWidth(width);
        m_portDragHint->setText(hint);
        m_portDragHint->adjustSize();
    }
    const QPoint pointer = m_view->mapFromScene(scenePos);
    const int gap = EditorTheme::SpaceLarge;
    const int bottom = viewport.height() - m_portDragHint->height();
    const int y = pointer.y() + gap <= bottom ? pointer.y() + gap : pointer.y() - gap - m_portDragHint->height();
    m_portDragHint->move(std::clamp(pointer.x() + gap, 0, std::max(0, viewport.width() - m_portDragHint->width())),
                         std::clamp(y, 0, std::max(0, bottom)));
    m_portDragHint->show();

    const auto &colors = EditorTheme::colors();
    // Neutral structural target-snap feedback only (solid accent vs dashed accent);
    // never use portCompatible green because TS Core performs semantic validation.
    QPen pen = targetNode
                   ? QPen(colors.accent, 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)
                   : QPen(colors.accent, 2.0, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
    m_portDrag->previewItem->setPen(pen);
    m_portDrag->previewItem->setPath(path);
}

void BlueprintV2View::finishPortDrag(const QPointF &scenePos)
{
    if (!m_portDrag || !m_portDrag->active) {
        return;
    }
    updatePortDrag(scenePos);

    QString fromNodeId = m_portDrag->sourceNodeId;
    QString fromPortId = m_portDrag->sourcePortId;
    QString toNodeId;
    QString toPortId;
    if (m_portDrag->hoveredTargetNode && m_portDrag->hoveredTargetPortIndex >= 0
        && m_portDrag->hoveredTargetPortIndex < m_portDrag->hoveredTargetNode->ports().size()) {
        toNodeId = m_portDrag->hoveredTargetNode->nodeId();
        toPortId = m_portDrag->hoveredTargetNode->ports().at(m_portDrag->hoveredTargetPortIndex).id;
    }

    cancelPortDrag();
    requestAddEdge(fromNodeId, fromPortId, toNodeId, toPortId);
}

void BlueprintV2View::requestAddEdge(const QString &fromNodeId, const QString &fromPortId,
                                      const QString &toNodeId, const QString &toPortId)
{
    if (!isTopologyEditable() || fromNodeId.isEmpty() || fromPortId.isEmpty()
        || toNodeId.isEmpty() || toPortId.isEmpty()) {
        return;
    }

    QSet<QString> existingEdgeIds = BlueprintV2CanvasHelpers::collectExistingEdgeIds(m_reply);
    existingEdgeIds.unite(m_pendingEdgeIds);
    const QString edgeId = BlueprintV2CanvasHelpers::generateNextEdgeId(existingEdgeIds);
    m_pendingEdgeIds.insert(edgeId);
    const QJsonArray edits{
        BlueprintV2CanvasHelpers::makeAddEdgeEdit(edgeId, fromNodeId, fromPortId, toNodeId, toPortId),
    };
    emit topologyRequested(edits);
}

void BlueprintV2View::cancelPortDrag()
{
    if (!m_portDrag) {
        return;
    }
    m_portDragHint->hide();
    if (m_scene) {
        for (QGraphicsItem *item : m_scene->items()) {
            if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
                node->cancelPortDrag();
            }
        }
        if (m_portDrag->previewItem) {
            m_scene->removeItem(m_portDrag->previewItem);
            delete m_portDrag->previewItem;
        }
    }
    m_portDrag->clearFields();
}

QRectF BlueprintV2View::nodesBoundingRect() const
{
    QRectF bounds;
    for (QGraphicsItem *item : m_scene->items()) {
        if (dynamic_cast<V2NodeItem *>(item)) {
            bounds = bounds.isNull() ? item->sceneBoundingRect()
                                     : bounds.united(item->sceneBoundingRect());
        }
    }
    return bounds;
}

void BlueprintV2View::expandSceneRect(const QPointF *extraPoint, double zoomHint)
{
    QRectF bounds = nodesBoundingRect();
    if (bounds.isNull()) {
        bounds = QRectF(0.0, 0.0, 1.0, 1.0);
    }

    const double currentZoom = (zoomHint > 0.0 && std::isfinite(zoomHint)) ? zoomHint : viewportZoom();
    const qreal effectiveZoom = std::max<qreal>(currentZoom, MinRestoreZoom);
    QSizeF vpSize(1200.0, 800.0);
    if (m_view && m_view->viewport()) {
        const QSize actual = m_view->viewport()->size();
        vpSize.setWidth(std::max<qreal>(actual.width(), 1200.0));
        vpSize.setHeight(std::max<qreal>(actual.height(), 800.0));
    }
    // Guarantee centerOn() has at least half the viewport's scene extent on all four sides
    // at the requested zoom so scrollbars never clamp or recenter away from the target.
    const qreal halfSceneW = vpSize.width() / (2.0 * effectiveZoom) + 512.0;
    const qreal halfSceneH = vpSize.height() / (2.0 * effectiveZoom) + 512.0;
    const qreal padX = std::max(ScenePadding, halfSceneW);
    const qreal padY = std::max(ScenePadding, halfSceneH);

    QRectF padded = bounds.adjusted(-padX, -padY, padX, padY);
    if (extraPoint && isFinitePoint(*extraPoint)) {
        const QRectF centerRoom(extraPoint->x() - halfSceneW,
                                extraPoint->y() - halfSceneH,
                                halfSceneW * 2.0,
                                halfSceneH * 2.0);
        padded = padded.united(centerRoom);
    }
    const QRectF current = m_scene->sceneRect();
    m_scene->setSceneRect(current.isNull() ? padded : current.united(padded));
}

void BlueprintV2View::applyFitToNodes(bool markUserChanged)
{
    const QRectF bounds = nodesBoundingRect();
    if (bounds.isNull()) {
        return;
    }
    const auto before = m_view->viewportTransform();
    m_suppressLayoutNotifications = true;
    m_view->fitInView(bounds.adjusted(-FitMargin, -FitMargin, FitMargin, FitMargin), Qt::KeepAspectRatio);
    const qreal zoom = m_view->transform().m11();
    if (zoom > 0.0 && std::isfinite(zoom)) {
        const qreal clamped = clampInteractiveZoom(zoom);
        const QPointF fitCenter = bounds.center();
        expandSceneRect(&fitCenter, clamped);
        if (!qFuzzyCompare(clamped, zoom)) {
            m_view->setTransform(QTransform::fromScale(clamped, clamped));
        }
        m_view->centerOn(fitCenter);
    }
    m_suppressLayoutNotifications = false;
    updateZoomLabel();
    if (markUserChanged && !qFuzzyCompare(before, m_view->viewportTransform())) {
        handleUserViewportChanged();
    }
}

void BlueprintV2View::applyViewportTransform(const QPointF &center, double zoom, bool markUserChanged)
{
    if (!isFinitePoint(center) || !std::isfinite(zoom) || zoom <= 0.0) {
        return;
    }
    const auto before = m_view->viewportTransform();
    m_suppressLayoutNotifications = true;
    expandSceneRect(&center, zoom);
    m_view->setTransform(QTransform::fromScale(zoom, zoom));
    m_view->centerOn(center);
    m_suppressLayoutNotifications = false;
    updateZoomLabel();
    if (markUserChanged && !qFuzzyCompare(before, m_view->viewportTransform())) {
        handleUserViewportChanged();
    }
}

void BlueprintV2View::handleNodeMoved(int sourceIndex, const QPointF &position)
{
    if (!isFinitePoint(position)) {
        return;
    }
    m_sessionPositions.insert(sourceIndex, position);
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            if (node->sourceIndex() == sourceIndex && !node->isDuplicateId() && !node->nodeId().isEmpty()) {
                m_sessionPositionsById.insert(node->nodeId(), position);
                break;
            }
        }
    }
    if (m_suppressLayoutNotifications) {
        return;
    }
    expandSceneRect(&position);
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    m_layoutDirty = true;
    updateBannerAndButtons();
    emit layoutChanged();
}

void BlueprintV2View::handleUserViewportChanged()
{
    if (m_suppressLayoutNotifications || !m_hasDocument) {
        return;
    }
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    m_layoutDirty = true;
    updateBannerAndButtons();
    emit layoutChanged();
}

void BlueprintV2View::showCanvasContextMenu(const QPoint &globalPos, const QPoint &viewportPos)
{
    if (!m_hasDocument) return;
    const QPointF scenePos = m_view->mapToScene(viewportPos);
    QGraphicsItem *hit = m_scene->itemAt(scenePos, m_view->transform());
    V2NodeItem *hitNode = nodeItemFrom(hit);
    V2EdgeItem *hitEdge = hitNode ? nullptr : selectableEdgeItemFrom(hit);

    QMenu menu(this);
    menu.setObjectName(QStringLiteral("v2CanvasContextMenu"));

    const bool editable = isTopologyEditable();
    const bool hasSelection = !selectedSourceIndices().isEmpty() || !selectedEdgeIds().isEmpty();

    QAction *editPropsAction = nullptr;
    QAction *deleteAction = nullptr;
    QHash<QAction *, QString> addNodeActions;
    QAction *templates = nullptr;
    QAction *saveTemplate = nullptr;

    if (hitNode) {
        editPropsAction = menu.addAction(tr("Edit properties…"));
        editPropsAction->setObjectName(QStringLiteral("v2EditPropertiesAction"));
        editPropsAction->setEnabled(canEditProperties());

        const int selectedCount = selectedSourceIndices().size() + selectedEdgeIds().size();
        deleteAction = menu.addAction(selectedCount > 1 ? tr("Delete Selected") : tr("Delete Node"));
        deleteAction->setObjectName(QStringLiteral("v2DeleteSelectionAction"));
        deleteAction->setEnabled(editable);
        menu.addSeparator();
    } else if (hitEdge) {
        const int selectedCount = selectedSourceIndices().size() + selectedEdgeIds().size();
        deleteAction = menu.addAction(selectedCount > 1 ? tr("Delete Selected") : tr("Delete Edge"));
        deleteAction->setObjectName(QStringLiteral("v2DeleteSelectionAction"));
        deleteAction->setEnabled(editable);
        menu.addSeparator();
    } else {
        if (editable && !m_catalogNodes.isEmpty()
            && !BlueprintV2CanvasHelpers::resolveSingleUnitId(m_reply, m_catalogUnitId).isEmpty()) {
            QMenu *addMenu = menu.addMenu(tr("Add Node"));
            addMenu->setObjectName(QStringLiteral("v2AddNodeMenu"));
            const QStringList categories = BlueprintV2CanvasHelpers::catalogCategories(m_catalogNodes);
            const bool groupByCategory = categories.size() > 1;
            QHash<QString, QMenu *> categoryMenus;
            for (const BlueprintV2CatalogNode &node : m_catalogNodes) {
                QMenu *targetMenu = addMenu;
                if (groupByCategory) {
                    targetMenu = categoryMenus.value(node.category, nullptr);
                    if (!targetMenu) {
                        targetMenu = addMenu->addMenu(categoryName(node.category));
                        categoryMenus.insert(node.category, targetMenu);
                    }
                }
                QAction *act = targetMenu->addAction(libraryName(node));
                act->setToolTip(libraryHint(node.typeId));
                addNodeActions.insert(act, node.typeId);
            }
        }
        if (editable && hasSelection) {
            deleteAction = menu.addAction(tr("Delete Selected"));
            deleteAction->setObjectName(QStringLiteral("v2DeleteSelectionAction"));
        }
        if (!addNodeActions.isEmpty() || deleteAction) {
            menu.addSeparator();
        }
    }

    if (editable && m_templateButton->isEnabled()) {
        if (!selectedSourceIndices().isEmpty()) {
            saveTemplate = menu.addAction(tr("Save selection as template…"));
            saveTemplate->setObjectName("v2SaveTemplateAction");
        }
        templates = menu.addAction(tr("Template library…"));
        templates->setObjectName("v2OpenTemplatesAction");
        menu.addSeparator();
    }
    QAction *undoAction = menu.addAction(tr("Undo"));
    undoAction->setObjectName(QStringLiteral("v2UndoAction"));
    undoAction->setEnabled(m_hasDocument && !m_busy && m_canUndo);
    QAction *redoAction = menu.addAction(tr("Redo"));
    redoAction->setObjectName(QStringLiteral("v2RedoAction"));
    redoAction->setEnabled(m_hasDocument && !m_busy && m_canRedo);

    menu.addSeparator();

    QAction *fit = menu.addAction(tr("Fit View"));
    fit->setObjectName(QStringLiteral("v2FitViewAction"));
    QAction *reset = menu.addAction(tr("Reset View"));
    reset->setObjectName(QStringLiteral("v2ResetViewAction"));
    QAction *selectAll = menu.addAction(tr("Select All"));
    selectAll->setObjectName(QStringLiteral("v2SelectAllAction"));

    menu.addSeparator();

    QAction *snap = menu.addAction(tr("Snap to grid"));
    snap->setObjectName(QStringLiteral("v2GridSnapAction"));
    snap->setCheckable(true);
    snap->setChecked(m_gridSnapEnabled);

    QAction *saveLayout = menu.addAction(tr("Save layout"));
    saveLayout->setObjectName(QStringLiteral("v2SaveLayoutAction"));
    saveLayout->setEnabled(m_layoutSaveEnabled && !m_busy);

    QAction *chosen = menu.exec(globalPos);
    if (!chosen) {
        return;
    }
    if (chosen == editPropsAction) {
        if (hitNode) {
            requestEditPropertiesForNode(hitNode->sourceIndex());
        } else {
            emit editPropertiesRequested();
        }
    } else if (chosen == deleteAction) {
        requestDeleteSelection();
    } else if (chosen == templates || chosen == saveTemplate) {
        openTemplateLibrary({}, chosen == saveTemplate);
    } else if (addNodeActions.contains(chosen)) {
        requestCreateNode(addNodeActions.value(chosen), scenePos);
    } else if (chosen == undoAction) {
        requestUndo();
    } else if (chosen == redoAction) {
        requestRedo();
    } else if (chosen == fit) {
        fitView();
    } else if (chosen == reset) {
        resetView();
    } else if (chosen == selectAll) {
        selectAllNodes();
    } else if (chosen == snap) {
        setGridSnapEnabled(snap->isChecked());
    } else if (chosen == saveLayout) {
        emit saveLayoutRequested();
    }
}

void BlueprintV2View::rebuildScene(bool preservePositions,
                                   bool preserveSelection,
                                   bool preserveViewport,
                                   const BlueprintV2Layout *savedLayout)
{
    QSet<int> preservedSelectionByIndex;
    QSet<QString> preservedSelectionById;
    QSet<QString> preservedSelectedEdgeIds;
    if (preserveSelection) {
        for (QGraphicsItem *item : m_scene->selectedItems()) {
            if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
                if (!node->isDuplicateId() && !node->nodeId().isEmpty()) {
                    preservedSelectionById.insert(node->nodeId());
                } else {
                    preservedSelectionByIndex.insert(node->sourceIndex());
                }
            } else if (auto *edge = dynamic_cast<V2EdgeItem *>(item)) {
                if (!edge->isChannel() && !edge->edgeId().isEmpty()) {
                    preservedSelectedEdgeIds.insert(edge->edgeId());
                }
            }
        }
    }

    const QRectF preservedSceneRect = m_scene->sceneRect();
    const QTransform preservedTransform = m_view->transform();
    const int preservedHScroll = m_view->horizontalScrollBar()->value();
    const int preservedVScroll = m_view->verticalScrollBar()->value();
    const bool preservedPendingRestore = preserveViewport && m_pendingViewportRestore;
    const bool preservedNeedsInitialFit = preserveViewport && m_needsInitialFit;
    QPointF preservedCenter;
    double preservedZoom = 1.0;
    if (preserveViewport) {
        preservedCenter = viewportCenter();
        preservedZoom = viewportZoom();
    }

    QHash<int, QPointF> oldPositionsByIndex = m_sessionPositions;
    if (preservePositions) {
        for (QGraphicsItem *item : m_scene->items()) {
            if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
                oldPositionsByIndex.insert(node->sourceIndex(), node->pos());
                if (!node->isDuplicateId() && !node->nodeId().isEmpty()) {
                    m_sessionPositionsById.insert(node->nodeId(), node->pos());
                }
            }
        }
    }

    clearSceneItems();
    m_sessionPositions.clear();
    if (!preserveViewport) {
        m_scene->setSceneRect(QRectF());
    }

    const auto &colors = EditorTheme::colors();
    m_scene->setBackgroundBrush(colors.canvas);
    updateBannerAndButtons();

    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();

    QHash<QString, int> idCounts;
    for (int i = 0; i < nodes.size(); ++i) {
        const QString nodeId = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!nodeId.isEmpty()) {
            ++idCounts[nodeId];
        }
    }

    // Compute deterministic grid-aligned default positions for every node.
    QVector<QPointF> defaultPositions(nodes.size());
    QVector<QSizeF> cardSizes(nodes.size());
    qreal rowY = 0.0;
    qreal rowHeight = 0.0;
    for (int i = 0; i < nodes.size(); ++i) {
        if (i > 0 && i % 2 == 0) {
            rowY = snapCoord(rowY + rowHeight + DefaultVerticalGap);
            rowHeight = 0.0;
        }
        const QJsonObject node = nodes.at(i).toObject();
        const QJsonArray ports = node.value(QStringLiteral("data")).toObject().value(QStringLiteral("ports")).toArray();
        PortRows rows;
        for (const auto &port : ports)
            rows.append(port.toObject()["direction"] == "out");
        const qreal cardHeight = portBaseY() + (rows.count() - 0.5) * portRowPitch() + 2;
        cardSizes[i] = QSizeF(NodeWidth, cardHeight);
        defaultPositions[i] = QPointF((i % 2) * DefaultHorizontalPitch, rowY);
        rowHeight = std::max(rowHeight, cardHeight);
    }

    // Resolve each node's target position (pending placement, preserved unique ID, preserved
    // duplicate sourceIndex, restored unique ID from savedLayout, or default).
    QVector<QPointF> resolvedPositions(nodes.size());
    QVector<bool> hasFixedPosition(nodes.size(), false);
    QSet<int> libraryNodes;
    bool appliedPendingPlacement = false;
    bool pendingSelectionMatched = false;
    for (int i = 0; i < nodes.size(); ++i) {
        const QString nodeId = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        const bool uniqueId = !nodeId.isEmpty() && idCounts.value(nodeId) == 1;
        if (uniqueId && m_pendingNodePositions.contains(nodeId)) {
            const auto placed = m_pendingNodePositions.take(nodeId);
            if (!placed) {
                libraryNodes.insert(i);
                appliedPendingPlacement = true;
            } else if (isFinitePoint(*placed)) {
                resolvedPositions[i] = *placed;
                hasFixedPosition[i] = true;
                appliedPendingPlacement = true;
            }
        } else if (preservePositions && uniqueId && m_sessionPositionsById.contains(nodeId)
                   && isFinitePoint(m_sessionPositionsById.value(nodeId))) {
            resolvedPositions[i] = m_sessionPositionsById.value(nodeId);
            hasFixedPosition[i] = true;
        } else if (preservePositions && !uniqueId && oldPositionsByIndex.contains(i)
                   && isFinitePoint(oldPositionsByIndex.value(i))) {
            resolvedPositions[i] = oldPositionsByIndex.value(i);
            hasFixedPosition[i] = true;
        } else if (!preservePositions && savedLayout && uniqueId && savedLayout->positions.contains(nodeId)) {
            const QPointF restored = savedLayout->positions.value(nodeId);
            if (isFinitePoint(restored)) {
                resolvedPositions[i] = restored;
                hasFixedPosition[i] = true;
            }
        }
        if (uniqueId && !m_pendingSelectNodeId.isEmpty() && nodeId == m_pendingSelectNodeId) {
            pendingSelectionMatched = true;
        }
    }

    // Reserve saved, manually placed and session positions first. Only move
    // automatically placed cards. Use scene rectangles, not origin distance.
    QVector<QRectF> occupied;
    for (int i = 0; i < nodes.size(); ++i) {
        if (hasFixedPosition[i])
            occupied.append(QRectF(resolvedPositions[i], cardSizes[i]));
    }
    const auto byLeft = [](const QRectF &a, const QRectF &b) { return a.left() < b.left(); };
    std::sort(occupied.begin(), occupied.end(), byLeft);
    for (int i = 0; i < nodes.size(); ++i) {
        if (hasFixedPosition[i] || libraryNodes.contains(i))
            continue;
        QRectF candidate(defaultPositions[i], cardSizes[i]);
        // Sweep right once to find a free interval for left-to-right wiring.
        for (const auto &other : std::as_const(occupied)) {
            if (other.left() >= candidate.right() + GridStep)
                break;
            if (candidate.intersects(other.adjusted(-GridStep, -GridStep, GridStep, GridStep)))
                candidate.moveLeft(snapCoord(other.right() + 2 * GridStep));
        }
        resolvedPositions[i] = candidate.topLeft();
        occupied.insert(std::lower_bound(occupied.begin(), occupied.end(), candidate, byLeft), candidate);
    }

    m_suppressLayoutNotifications = true;
    QSignalBlocker blocked(m_scene);

    QVector<V2NodeItem *> items;
    items.reserve(nodes.size());
    QVector<QRectF> occupiedBounds;
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject node = nodes.at(i).toObject();
        const QString nodeId = node.value(QStringLiteral("nodeId")).toString();
        const bool known = node.value(QStringLiteral("kind")).toString() == QStringLiteral("known");
        const bool duplicateId = !nodeId.isEmpty() && idCounts.value(nodeId) > 1;
        const QJsonObject data = node.value(QStringLiteral("data")).toObject();
        const QJsonArray ports = data.value(QStringLiteral("ports")).toArray();

        QHash<QString, int> portIdCounts;
        for (int p = 0; p < ports.size(); ++p) {
            const QString pid = ports.at(p).toObject().value(QStringLiteral("id")).toString();
            if (!pid.isEmpty()) {
                ++portIdCounts[pid];
            }
        }

        QVector<V2NodeItem::PortVisual> portVisuals;
        portVisuals.reserve(ports.size());
        PortRows rows;
        for (int p = 0; p < ports.size(); ++p) {
            const QJsonObject port = ports.at(p).toObject();
            const QString portId = port.value(QStringLiteral("id")).toString();
            const QString portName = port.value(QStringLiteral("name")).toString();
            const QString direction = port.value(QStringLiteral("direction")).toString();
            const QString kind = port.value(QStringLiteral("kind")).toString();
            const QString typeId = port.value(QStringLiteral("typeId")).toString();
            portVisuals.append(V2NodeItem::PortVisual{
                portId,
                portName,
                direction,
                kind,
                typeId,
                direction == QStringLiteral("out"),
                direction == QStringLiteral("in"),
                !portId.isEmpty() && portIdCounts.value(portId) > 1,
                portBaseY() + rows.append(direction == "out") * portRowPitch(),
            });
        }

        const QRectF cardRect(QPointF(), cardSizes.at(i));
        auto *item = new V2NodeItem(
            i,
            nodeId,
            node.value(QStringLiteral("typeId")).toString(),
            known,
            duplicateId,
            cardRect,
            node,
            std::move(portVisuals),
            m_groupDrag,
            [this] { return m_gridSnapEnabled; },
            [this] { return isTopologyEditable(); },
            [this](int sourceIndex, const QPointF &position) { handleNodeMoved(sourceIndex, position); },
            [this](int sourceIndex, int portIndex) { beginPortDrag(sourceIndex, portIndex); },
            [this](const QPointF &scenePos) { updatePortDrag(scenePos); },
            [this](const QPointF &scenePos) { finishPortDrag(scenePos); },
            [this](int sourceIndex) { requestEditPropertiesForNode(sourceIndex); });
        m_scene->addItem(item);
        if (!libraryNodes.isEmpty() && !libraryNodes.contains(i))
            occupiedBounds.append(item->boundingRect().translated(resolvedPositions[i]));

        if (pendingSelectionMatched) {
            if (!duplicateId && (nodeId == m_pendingSelectNodeId || m_templateOffsets.contains(nodeId))) {
                item->setSelected(true);
            }
        } else if (!duplicateId && !nodeId.isEmpty()) {
            if (preservedSelectionById.contains(nodeId)) {
                item->setSelected(true);
            }
        } else if (preservedSelectionByIndex.contains(i)) {
            item->setSelected(true);
        }
        items.append(item);
    }

    // Place library additions using the final card bounds, including port hit areas.
    // Keep explicit drops, restored positions and older cards exactly in place.
    const auto viewport = m_view->mapToScene(m_view->viewport()->rect().adjusted(4, 4, -4, -4)).boundingRect();
    // Place a template as one rectangle so its internal spacing survives.
    // Reuse the measured card bounds and the existing collision-aware search.
    QRectF templateBounds;
    if (pendingSelectionMatched && !m_templateOffsets.isEmpty()) {
        for (const auto *item : std::as_const(items))
            if (m_templateOffsets.contains(item->nodeId()))
                templateBounds |= item->boundingRect().translated(m_templateOffsets.value(item->nodeId()));
    }
    const auto origin = templateBounds.isEmpty() ? QPointF()
        : libraryNodePosition(templateBounds, viewport, occupiedBounds, m_gridSnapEnabled);
    QRectF reveal;
    for (auto *item : std::as_const(items)) {
        const int i = item->sourceIndex();
        QPointF position = resolvedPositions[i];
        if (libraryNodes.contains(i)) {
            const auto groupPosition = origin + m_templateOffsets.value(item->nodeId());
            position = m_templateOffsets.contains(item->nodeId()) && isFinitePoint(groupPosition)
                ? groupPosition : libraryNodePosition(item->boundingRect(), viewport, occupiedBounds, m_gridSnapEnabled);
            occupiedBounds.append(item->boundingRect().translated(position));
            if (item->nodeId() == m_pendingSelectNodeId) reveal = occupiedBounds.constLast();
        }
        item->setPosSuppressed(position);
        m_sessionPositions.insert(i, position);
        if (!item->isDuplicateId() && !item->nodeId().isEmpty())
            m_sessionPositionsById.insert(item->nodeId(), position);
    }

    if (pendingSelectionMatched) {
        m_templateOffsets.clear();
        m_pendingSelectNodeId.clear();
    }

    QStringList relationships;
    const auto resolveEndpoint = [&](const QJsonObject &ep, int &nodeIndex, int &portIndex) -> bool {
        int foundIndex = -1;
        for (int i = 0; i < nodes.size(); ++i) {
            const QJsonObject n = nodes.at(i).toObject();
            if (n.value(QStringLiteral("nodeId")) == ep.value(QStringLiteral("nodeId"))) {
                if (foundIndex != -1) {
                    return false;
                }
                foundIndex = i;
            }
        }
        if (foundIndex < 0) {
            return false;
        }
        const QJsonObject n = nodes.at(foundIndex).toObject();
        if (ep.contains(QStringLiteral("unitId"))
            && ep.value(QStringLiteral("unitId")) != n.value(QStringLiteral("unitId"))) {
            return false;
        }
        const QJsonArray ports = n.value(QStringLiteral("data")).toObject().value(QStringLiteral("ports")).toArray();
        int count = 0;
        int matchedPort = 0;
        for (int p = 0; p < ports.size(); ++p) {
            if (ports.at(p).toObject().value(QStringLiteral("id")) == ep.value(QStringLiteral("portId"))) {
                ++count;
                matchedPort = p;
            }
        }
        if (count != 1) {
            return false;
        }
        nodeIndex = foundIndex;
        portIndex = matchedPort;
        return true;
    };

    const QJsonObject document = m_reply.value(QStringLiteral("document")).toObject();
    for (const char *collection : {"edges", "channels"}) {
        const QString collectionName = QString::fromLatin1(collection);
        const bool isChannel = collectionName == QStringLiteral("channels");
        for (const QJsonValue &value : document.value(collectionName).toArray()) {
            const QJsonObject relation = value.toObject();
            int sourceNodeIdx = -1;
            int sourcePortIdx = -1;
            int targetNodeIdx = -1;
            int targetPortIdx = -1;
            const bool resolved = resolveEndpoint(relation.value(QStringLiteral("source")).toObject(),
                                                  sourceNodeIdx, sourcePortIdx)
                                  && resolveEndpoint(relation.value(QStringLiteral("target")).toObject(),
                                                     targetNodeIdx, targetPortIdx);
            const QString edgeId = relation.value(QStringLiteral("id")).toString();
            const QString label = (isChannel ? tr("Declared channel (metadata only)") : tr("Edge"))
                                  + QStringLiteral(" · ")
                                  + edgeId;
            relationships << label
                                 + (resolved ? tr(" — displayed")
                                             : tr(" — unresolved: ambiguous or missing node/port endpoint"));
            if (resolved) {
                auto *edge = new V2EdgeItem(edgeId,
                                            items[sourceNodeIdx], sourcePortIdx,
                                            items[targetNodeIdx], targetPortIdx,
                                            isChannel, label);
                m_scene->addItem(edge);
                items[sourceNodeIdx]->addEdge(edge);
                if (targetNodeIdx != sourceNodeIdx) {
                    items[targetNodeIdx]->addEdge(edge);
                }
                if (!pendingSelectionMatched && !isChannel && preservedSelectedEdgeIds.contains(edgeId)) {
                    edge->setSelected(true);
                }
            }
        }
    }

    QString diagnostics = tr("Diagnostics") + QLatin1Char('\n');
    const QJsonArray ds = m_reply.value(QStringLiteral("diagnostics")).toArray();
    if (ds.isEmpty()) {
        diagnostics += tr("No diagnostics.") + QLatin1Char('\n');
    }
    for (const QJsonValue &value : ds) {
        const auto diagnostic = value.toObject();
        QStringList parts{diagnostic["code"].toString()};
        auto nodeId = diagnostic["nodeId"].toString();
        const auto portId = diagnostic["portId"].toString();
        if (!nodeId.isEmpty()) {
            if (!portId.isEmpty())
                nodeId += QLatin1Char('.') + portId;
            parts << nodeId;
        }
        parts << diagnostic["message"].toString();
        // A JSON path identifies the exact occurrence even when node IDs repeat.
        const auto path = diagnostic["path"].toString();
        if (!path.isEmpty())
            parts << path;
        diagnostics += parts.join(QStringLiteral(" · ")) + QLatin1Char('\n');
    }
    diagnostics += QLatin1Char('\n') + tr("Relationships") + QLatin1Char('\n')
                   + relationships.join(QLatin1Char('\n'));
    m_documentDiagnostics = diagnostics;
    showDiagnostics();

    static_cast<V2GraphicsScene *>(m_scene)->reroute();
    // The view must receive sceneRectChanged before centering on the saved viewport.
    blocked.unblock();
    expandSceneRect(preserveViewport ? &preservedCenter : nullptr,
                    preserveViewport ? preservedZoom : 0.0);
    m_suppressLayoutNotifications = false;

    refreshFindMatches();
    showSelection();

    if (preserveViewport) {
        m_pendingViewportRestore = preservedPendingRestore;
        m_needsInitialFit = preservedNeedsInitialFit;
        if (!preservedPendingRestore) {
            if (m_scene->sceneRect() == preservedSceneRect) {
                m_suppressLayoutNotifications = true;
                m_view->setTransform(preservedTransform);
                m_view->horizontalScrollBar()->setValue(preservedHScroll);
                m_view->verticalScrollBar()->setValue(preservedVScroll);
                m_suppressLayoutNotifications = false;
            } else {
                applyViewportTransform(preservedCenter, preservedZoom, /*markUserChanged=*/false);
            }
        }
    } else if (savedLayout && isFinitePoint(savedLayout->center)
               && std::isfinite(savedLayout->zoom) && savedLayout->zoom > 0.0) {
        const double zoom = clampRestoredZoom(savedLayout->zoom);
        applyViewportTransform(savedLayout->center, zoom, /*markUserChanged=*/false);
        if (!isVisible()) {
            m_pendingViewportRestore = true;
            m_pendingViewportCenter = savedLayout->center;
            m_pendingViewportZoom = zoom;
        }
    } else {
        applyFitToNodes(/*markUserChanged=*/false);
        if (!isVisible()) {
            m_needsInitialFit = true;
        }
    }

    if (appliedPendingPlacement) {
        if (!reveal.isEmpty()) {
            const auto visible = m_view->mapToScene(m_view->viewport()->rect().adjusted(4, 4, -4, -4)).boundingRect();
            const auto offset = panToRevealCard(reveal, visible);
            const auto center = viewportCenter();
            if (!offset.isNull() || !isFinitePoint(center)) {
                // centerOn rounds to integer scrollbar positions. Leave a pixel for rounding.
                const auto zoom = viewportZoom();
                const auto target = boundedPosition(center + offset, MaximumCoordinate - 1.0 / zoom);
                applyViewportTransform(target, zoom, false);
            }
        }
        m_layoutDirty = true;
        updateBannerAndButtons();
        emit layoutChanged(appliedPendingPlacement);
    }
}
