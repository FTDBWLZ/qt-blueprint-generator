#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <memory>
#include <optional>

#include "app/blueprint_v2_canvas_helpers.h"
#include "app/blueprint_v2_layout.h"

class QCheckBox;
class QComboBox;
class QGraphicsPathItem;
class QGraphicsScene;
class QGraphicsView;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QSplitter;
class QToolButton;
class QTreeWidget;
struct BlueprintV2GroupDragState;
struct BlueprintV2PortDragState;

class BlueprintV2View final : public QWidget {
    Q_OBJECT
public:
    static constexpr qreal GridStep = 24.0;
    static constexpr qreal MinZoom = 0.25;
    static constexpr qreal MaxZoom = 3.0;

    explicit BlueprintV2View(QWidget *parent = nullptr);
    ~BlueprintV2View() override;

    // Loads a newly opened or explicitly reloaded v2 document and resets session layout state.
    // When savedLayout is non-null, unique node IDs restore their saved positions (duplicate or
    // empty IDs are never populated from savedLayout) and viewport restores center/zoom.
    void openDocument(const QJsonObject &reply, const BlueprintV2Layout *savedLayout = nullptr);

    // Refreshes the active document in-place (e.g. after B2 preview or verified save),
    // preserving per-node positions, multi-selection, and viewport state.
    void setReply(const QJsonObject &reply);

    // Refreshes visuals for theme or language changes without losing positions, selection, or viewport.
    void refreshPresentation();

    // Clears the current document and session layout state (e.g. when exiting v2 mode).
    void clearDocument();

    QGraphicsView *graphicsView() const { return m_view; }
    int selectedSourceIndex() const;
    QString selectedNodeType() const;
    QVector<int> selectedSourceIndices() const;
    QStringList selectedEdgeIds() const;

    // Layout and viewport inspection / controls.
    BlueprintV2Layout exportLayout() const;
    QPointF nodePosition(int sourceIndex) const;
    QPointF viewportCenter() const;
    double viewportZoom() const;
    void setViewportState(const QPointF &center, double zoom);
    void fitView();
    void resetView();
    void selectAllNodes();

    bool isGridSnapEnabled() const { return m_gridSnapEnabled; }
    void setGridSnapEnabled(bool enabled);
    qreal gridStep() const { return GridStep; }

    bool isLayoutModified() const { return m_layoutDirty; }
    void setLayoutModified(bool modified);
    void setLayoutSaveState(bool enabled, bool modified, const QString &status = {});

    void setEditState(bool writable, bool busy, const QString &reason = {});
    void setGenerationCapability(bool available, const QString &hint = {}, const QJsonObject &diagnostic = {});
    void setOperationStatus(const QString &text);
    QString operationStatus() const;
    void setLayoutStatus(const QString &text);
    // Check codes and locations of the last failure, listed under Developer information.
    void setFailureDetail(const QString &text);

    // P2D canvas editor state & catalog contract.
    void setEditorCatalog(const QJsonArray &nodes, const QString &unitId);
    void setEditorCatalog(const QJsonArray &nodes, const QString &unitId, const QJsonObject &registry);
    // A host may provide an isolated user library. Never read this path from project data.
    void openTemplateLibrary(const QString &storageDirectory = {}, bool saveSelection = false);
    void setEditorState(bool editable, bool canUndo, bool canRedo, const QString &error = {});

signals:
    void saveLayoutRequested();
    void layoutChanged(bool appliedPendingPlacement = false);
    void selectionChanged();
    void topologyRequested(const QJsonArray &edits);
    void undoRequested();
    void redoRequested();
    void editPropertiesRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    bool isTopologyEditable() const;
    bool canEditProperties() const;
    void showDocumentControls(bool visible);
    void rebuildScene(bool preservePositions, bool preserveSelection, bool preserveViewport,
                      const BlueprintV2Layout *savedLayout);
    void clearSceneItems();
    void showSelection();
    void refreshFindMatches();
    void updateFindStatus(int selectedIndex);
    void showFindResult(int direction);
    void updateBannerAndButtons();
    void showDiagnostics();
    void retranslateUi();
    void rebuildNodeLibraryCategories();
    void rebuildNodeLibraryTree();
    void updateNodeLibraryVisibilityAndState();
    QString selectedLibraryTypeId() const;
    void requestCreateNode(const QString &typeId, std::optional<QPointF> scenePos = {});
    void requestDeleteSelection();
    void requestUndo();
    void requestRedo();
    void requestEditPropertiesForNode(int sourceIndex);
    void requestAddEdge(const QString &fromNodeId, const QString &fromPortId,
                        const QString &toNodeId, const QString &toPortId);
    void locateMissingInput();
    void beginPortDrag(int sourceNodeIndex, int sourcePortIndex);
    void updatePortDrag(const QPointF &scenePos);
    void finishPortDrag(const QPointF &scenePos);
    void cancelPortDrag();
    void expandSceneRect(const QPointF *extraPoint = nullptr, double zoomHint = 0.0);
    QRectF nodesBoundingRect() const;
    void applyFitToNodes(bool markUserChanged);
    void applyViewportTransform(const QPointF &center, double zoom, bool markUserChanged);
    void handleNodeMoved(int sourceIndex, const QPointF &position);
    void handleUserViewportChanged();
    void showCanvasContextMenu(const QPoint &globalPos, const QPoint &viewportPos);

    std::shared_ptr<BlueprintV2GroupDragState> m_groupDrag;
    std::unique_ptr<BlueprintV2PortDragState> m_portDrag;

    QJsonObject m_reply;
    bool m_hasDocument = false;

    QSplitter *m_mainSplitter = nullptr;
    QSplitter *m_details = nullptr;
    QWidget *m_nodeLibraryPanel = nullptr;
    QLabel *m_libraryTitle = nullptr;
    QComboBox *m_libraryCategoryCombo = nullptr;
    QLineEdit *m_librarySearchEdit = nullptr;
    bool m_librarySearchComposing = false;
    QString m_singleLibraryMatch;
    QTreeWidget *m_libraryTree = nullptr;
    QPushButton *m_addNodeButton = nullptr;
    QPushButton *m_templateButton = nullptr;
    QJsonObject m_templateRegistry;
    QHash<QString, QPointF> m_templateOffsets;
    quint64 m_templateEpoch = 0;

    QGraphicsScene *m_scene = nullptr;
    QGraphicsView *m_view = nullptr;
    QLabel *m_portDragHint = nullptr;
    QCheckBox *m_developerInfo = nullptr;
    QLabel *m_propertiesTitle = nullptr;
    QPlainTextEdit *m_properties = nullptr;
    QPlainTextEdit *m_diagnostics = nullptr;
    QString m_documentDiagnostics;
    QString m_failureDetail;
    QLabel *m_banner = nullptr;
    QToolButton *m_findButton = nullptr;
    void updateZoomLabel();
    QToolButton *m_locateSelection = nullptr;
    QToolButton *m_zoomIn = nullptr;
    QToolButton *m_zoomOut = nullptr;
    QToolButton *m_libraryToggle = nullptr;
    QLabel *m_zoomLabel = nullptr;
    QLabel *m_emptyGuide = nullptr;
    QLabel *m_libraryGuide = nullptr;
    QToolButton *m_fitButton = nullptr;
    QWidget *m_findBar = nullptr;
    QLineEdit *m_findEdit = nullptr;
    QLabel *m_findStatus = nullptr;
    QToolButton *m_findPrevious = nullptr;
    QToolButton *m_findNext = nullptr;
    QToolButton *m_findClose = nullptr;
    QVector<int> m_findMatches;
    QLabel *m_missingInputHint = nullptr;
    QPushButton *m_locateInputButton = nullptr;
    QPushButton *m_connectInputButton = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_layoutStatus = nullptr;
    QLabel *m_editorErrorLabel = nullptr;
    QPushButton *m_editButton = nullptr;
    QPushButton *m_saveLayoutButton = nullptr;
    QPushButton *m_undoButton = nullptr;
    QPushButton *m_redoButton = nullptr;
    QCheckBox *m_gridSnapCheck = nullptr;

    QHash<int, QPointF> m_sessionPositions;
    QHash<QString, QPointF> m_sessionPositionsById;
    // A library activation has no fixed position until its card has been measured.
    QHash<QString, std::optional<QPointF>> m_pendingNodePositions;
    QSet<QString> m_pendingNodeIds;
    QSet<QString> m_pendingEdgeIds;
    QString m_pendingSelectNodeId;

    QVector<BlueprintV2CatalogNode> m_catalogNodes;
    QString m_catalogUnitId;
    bool m_librarySplitterInitialized = false;

    bool m_writable = false;
    bool m_busy = false;
    QString m_readOnlyReason;
    bool m_hasEditorState = false;
    bool m_topologyEditable = false;
    bool m_canUndo = false;
    bool m_canRedo = false;
    QString m_editorError;
    bool m_generationAvailable = false;
    QString m_generationHint;
    BlueprintV2IncidentEdgeInfo m_missingConnection;

    bool m_layoutSaveEnabled = false;
    bool m_layoutDirty = false;
    bool m_gridSnapEnabled = false;
    bool m_suppressLayoutNotifications = false;

    bool m_needsInitialFit = false;
    bool m_pendingViewportRestore = false;
    QPointF m_pendingViewportCenter;
    double m_pendingViewportZoom = 1.0;
};
