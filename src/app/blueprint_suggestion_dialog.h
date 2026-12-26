#pragma once

#include "app/blueprint_v2_layout.h"
#include "app/generation_controller.h"

#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>

class BlueprintV2Reader;
class BlueprintV2View;
class QComboBox;
class QGraphicsView;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;

// One immutable editor snapshot. Only the caller can commit a verified preview.
struct BlueprintSuggestionContext
{
    QString node, entry, language;
    int timeoutMs = 15000;
    QJsonObject baseline, accepted, registry;
    QJsonArray edits;
    BlueprintV2Layout layout;
    GenerationController::ClientFactory clientFactory;
    std::function<bool()> stillCurrent;
    std::function<bool()> onlineAllowed;
};

class BlueprintSuggestionDialog final : public QDialog
{
    Q_OBJECT
public:
    explicit BlueprintSuggestionDialog(BlueprintSuggestionContext context, QWidget *parent = nullptr);
    QJsonObject verifiedPreview() const { return m_preview; }
    QJsonArray editsFromBaseline() const { return m_combined; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    enum class Stage { Idle, Online, Suggest, Preview };
    QString mode() const;
    void changeMode();
    void setStage(Stage stage, const QString &status);
    void invalidate(const QString &message);
    void requestSuggestion(const QJsonValue &edits = QJsonValue::Undefined);
    void askProvider();
    void receiveSuggestion(const QJsonObject &reply, const QString &error);
    void showPreview(const QJsonObject &reply);
    void editConnection(int index);
    void updateConnection();
    void fit();

    const BlueprintSuggestionContext m_context;
    BlueprintV2Reader *m_reader = nullptr;
    QComboBox *m_mode = nullptr;
    QPlainTextEdit *m_prompt = nullptr;
    QPushButton *m_local = nullptr;
    QPushButton *m_online = nullptr;
    QPushButton *m_validate = nullptr;
    QPushButton *m_apply = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_impact = nullptr;
    QTableWidget *m_changes = nullptr;
    QTabWidget *m_tabs = nullptr;
    QGraphicsView *m_graph = nullptr;
    BlueprintV2View *m_snapshot = nullptr;
    QComboBox *m_edge = nullptr;
    QComboBox *m_from = nullptr;
    QComboBox *m_to = nullptr;
    QPlainTextEdit *m_details = nullptr;
    Stage m_stage = Stage::Idle;
    QJsonArray m_combined;
    QJsonObject m_result, m_preview;
    QPointer<IAiClient> m_client;
};
