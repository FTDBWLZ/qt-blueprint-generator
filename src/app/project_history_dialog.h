#pragma once

#include "app/project_history.h"
#include <QDialog>
#include <functional>

class QComboBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class ReviewDiffWidget;

class ProjectHistoryDialog final : public QDialog {
    Q_OBJECT
public:
    ProjectHistoryDialog(const QString &blueprint, const QString &workspace, const QString &hash,
                         std::function<bool()> current, QWidget *parent);
    QString restoredBlueprint() const { return m_restored; }

private:
    void reload(const QString &preferred = {});
    void selectVersion(int row);
    void showFile(int index);
    void saveVersion();
    void deleteVersion();
    void restoreVersion();
    bool current();

    ProjectHistory::Store m_store;
    ProjectHistory::Catalog m_catalog;
    ProjectHistory::Preview m_preview;
    QString m_blueprint, m_restored;
    std::function<bool()> m_current;
    QListWidget *m_versions;
    QLabel *m_usage, *m_status, *m_note;
    QPlainTextEdit *m_structure;
    QComboBox *m_files;
    ReviewDiffWidget *m_diff;
    QPushButton *m_restore, *m_delete;
};
