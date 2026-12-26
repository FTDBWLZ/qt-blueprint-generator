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
    enum class Stage { Idle, Preflight, Confirm, Online, Suggest, Preview, Closed };
    QString mode() const;
    void changeMode();
    void setStage(Stage stage, const QString &status);
    void invalidate(const QString &message);
    void showOrigin(const QString &text);
    void clarify(const QString &origin);
    void requestSuggestion(const QJsonValue &edits = QJsonValue::Undefined);
    void askProvider();
    bool preflightCurrent() const;
    void confirmProvider();
    void sendToProvider(const AiProviderSettings &provider, const QString &task);
    void receiveSuggestion(const QJsonObject &reply, const QString &error);
    void showPreview(const QJsonObject &reply);
    void editConnection(int index);
    void updateConnection();
    void fit();
    void zoomPreview(qreal factor);

    const BlueprintSuggestionContext m_context;
    const QString m_families;
    const bool m_workflow;
    BlueprintV2Reader *m_reader = nullptr;
    QComboBox *m_mode = nullptr;
    QPlainTextEdit *m_prompt = nullptr;
    QPushButton *m_local = nullptr;
    QPushButton *m_online = nullptr;
    QPushButton *m_validate = nullptr;
    QPushButton *m_apply = nullptr;
    QLabel *m_origin = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_impact = nullptr;
    QTableWidget *m_changes = nullptr;
    QTabWidget *m_tabs = nullptr;
    QGraphicsView *m_graph = nullptr;
    qreal m_fitScale = 1.0;
    bool m_manualEdits = false;
    BlueprintV2View *m_snapshot = nullptr;
    QComboBox *m_edge = nullptr;
    QComboBox *m_from = nullptr;
    QComboBox *m_to = nullptr;
    QPlainTextEdit *m_details = nullptr;
    Stage m_stage = Stage::Idle;
    QString m_checkedPrompt, m_checkedMode, m_previousStatus;
    QJsonArray m_combined;
    QJsonObject m_result, m_preview;
    QPointer<IAiClient> m_client;
};
