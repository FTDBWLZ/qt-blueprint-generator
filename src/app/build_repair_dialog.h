#pragma once

#include "app/generation_controller.h"
#include "workspace/build_repair.h"
#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;
class ReviewCodeEdit;
class ReviewDiffWidget;

class BuildRepairDialog final : public QDialog
{
    Q_OBJECT
public:
    struct Context {
        GenerationController::ClientFactory clientFactory;
        std::function<bool()> current;
        std::function<bool(QString *)> beforeApply;
    };

    BuildRepairDialog(BuildRepair::Report report, Context context, QWidget *parent = nullptr);
signals:
    void repairApplied(bool rebuild);

private:
    bool rebuildRequested() const;
    void selectIssue(int index);
    void loadLine();
    void resetDraft();
    void refreshDiff();
    void updateControls();
    void ask();
    void dispatch(const AiProviderSettings &provider, BuildRepair::Suggestion suggestion);
    void finishRequest(const QString &message, bool cancel = false);
    void confirmApply();
    bool isCurrent() const;
    bool hasChanges() const;
    const BuildRepair::Issue &issue() const;

    BuildRepair::Report m_report;
    Context m_context;
    const BuildRepair::Source *m_source = nullptr;
    QObject *m_session = nullptr;
    QPointer<IAiClient> m_client;
    QUuid m_request;
    QString m_reviewed;
    bool m_invalid = false;
    QComboBox *m_issues;
    QLabel *m_diagnostic;
    QLabel *m_explanation;
    QLabel *m_status;
    QWidget *m_review;
    ReviewDiffWidget *m_diff;
    ReviewCodeEdit *m_editor;
    QSpinBox *m_line;
    QTimer *m_refresh;
    QPushButton *m_ask;
    QPushButton *m_stop;
    QPushButton *m_discard;
    QPushButton *m_apply;
    QCheckBox *m_rebuild;
};
