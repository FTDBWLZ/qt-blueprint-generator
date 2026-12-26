#pragma once

#include <QDialog>
#include <QJsonObject>

class BlueprintV2Reader;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;

class BlueprintV2ProjectDialog final : public QDialog {
    Q_OBJECT
public:
    explicit BlueprintV2ProjectDialog(QWidget *parent = nullptr);

    static QString builtInBundlePath(); // Original library, also pinned by the offline example.
    static QString pipelineBundlePath();
    static QString builtInBundleFor(const QJsonArray &locks);
    QString directory() const;
    void setDirectory(const QString &directory);
    QString projectId() const;
    QString projectName() const;
    QString targetId() const;
    QJsonObject registry() const;
    void setConfiguration(const QString &node, const QString &entry);
    QString folderName() const;
    void showCreationError(const QString &error);
    void accept() override;

protected:
    bool event(QEvent *event) override;

private:
    void showLocation(const QString &message, bool invalid);
    void scheduleCatalog();
    void refreshCatalog();
    bool readBundle(QString *error);
    void handleReaderFinished(const QJsonObject &reply, const QString &error);
    void updateAcceptState();

    BlueprintV2Reader *m_reader = nullptr;
    QLineEdit *m_directory = nullptr;
    QLabel *m_directoryHint = nullptr;
    QString m_pendingCreationError;
    QLineEdit *m_projectId = nullptr;
    QLineEdit *m_projectName = nullptr;
    QLineEdit *m_folder = nullptr;
    QString m_suggestedId;
    QComboBox *m_librarySource = nullptr;
    QLineEdit *m_bundle = nullptr;
    QComboBox *m_targets = nullptr;
    QListWidget *m_nodes = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_accept = nullptr;
    QTimer *m_catalogTimer = nullptr;
    QJsonObject m_registry;
    bool m_bundleValid = true;
    bool m_catalogPending = false;
};
