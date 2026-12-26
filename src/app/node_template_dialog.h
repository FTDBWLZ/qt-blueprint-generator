#pragma once

#include "app/node_templates.h"

#include <QDialog>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

class NodeTemplateDialog final : public QDialog
{
    Q_OBJECT
public:
    explicit NodeTemplateDialog(const NodeTemplates::Context &context, const QVector<int> &selection,
                                const QHash<QString, QPointF> &positions, QWidget *parent = nullptr,
                                const QString &storageDirectory = {});
    NodeTemplates::Plan plan() const { return m_plan; }
    void saveSelection();

private:
    bool eventFilter(QObject *watched, QEvent *event) override;
    int currentIndex() const;
    QJsonObject current() const;
    void refresh(int preferred = -1);
    void showVersion();
    void editCopy(const QJsonObject &entry, bool newVersion);
    void importFile();
    void exportFile();
    void removeVersion();
    void insert();
    void message(const QString &text);
    NodeTemplates::Context m_context;
    NodeTemplateLibrary m_library;
    QJsonObject m_selection;
    QString m_captureError;
    NodeTemplates::Plan m_plan;
    bool m_composing = false;
    QLineEdit *m_filter;
    QListWidget *m_list;
    QLabel *m_title;
    QPlainTextEdit *m_summary;
    QTableWidget *m_parameters;
    QLabel *m_message;
    QPushButton *m_insert;
    QPushButton *m_copy;
    QPushButton *m_export;
    QPushButton *m_remove;
};
