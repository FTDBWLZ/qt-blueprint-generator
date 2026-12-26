#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"

#include <QtTest>
#include <QComboBox>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <functional>

namespace {
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
void write(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}
QJsonObject bundle() {
    const QByteArray bytes = read(QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(QStringLiteral("trust.json")));
    return QJsonDocument::fromJson(bytes).object();
}
QByteArray blueprintText() {
    return read(QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(QStringLiteral("blueprint.json")));
}
void configure(BlueprintV2Reader &reader) {
    reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
}
void configure(BlueprintV2ProjectDialog &dialog) {
    dialog.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
}
QString sha256(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}
bool waitUntil(const std::function<bool()> &predicate, int timeout = 20000) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!predicate() && elapsed.elapsed() < timeout) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return predicate();
}
bool waitForSignal(QSignalSpy &spy, int count, int timeout = 20000) {
    return waitUntil([&] { return spy.size() >= count; }, timeout);
}
}

class BlueprintV2ProjectTest : public QObject {
    Q_OBJECT
private slots:
    void readerCatalogCreateAndSaveAsUseIndependentTrust() {
        const QJsonObject registry = bundle();
        QVERIFY(registry.value(QStringLiteral("descriptors")).isArray());
        QVERIFY(registry.value(QStringLiteral("trustedLocks")).isArray());

        BlueprintV2Reader reader;
        configure(reader);
        QSignalSpy done(&reader, &BlueprintV2Reader::finished);

        reader.catalog(registry);
        QVERIFY(waitForSignal(done, 1));
        QVERIFY2(done.at(0).at(1).toString().isEmpty(), qPrintable(done.at(0).at(1).toString()));
        const auto catalogReply = done.at(0).at(0).toJsonObject();
        QCOMPARE(catalogReply.value(QStringLiteral("protocolVersion")).toInt(), 2);
        QCOMPARE(catalogReply.value(QStringLiteral("operation")).toString(), QStringLiteral("catalog"));
        QCOMPARE(catalogReply.value(QStringLiteral("canGenerate")).toBool(true), false);
        const auto catalogResult = catalogReply.value(QStringLiteral("result")).toObject();
        QCOMPARE(catalogResult.value(QStringLiteral("status")).toString(), QStringLiteral("catalog"));
        const auto targets = catalogResult.value(QStringLiteral("targets")).toArray();
        QCOMPARE(targets.size(), 1);
        QCOMPARE(targets.at(0).toObject().value(QStringLiteral("targetId")).toString(), QStringLiteral("org.blueprint.qt/widgets"));
        QCOMPARE(targets.at(0).toObject().value(QStringLiteral("pluginId")).toString(), QStringLiteral("org.blueprint.qt"));
        const auto nodes = catalogResult.value(QStringLiteral("nodes")).toArray();
        QCOMPARE(nodes.size(), 4);
        bool foundStart = false;
        for (const auto &value : nodes) {
            const auto node = value.toObject();
            QVERIFY(node.value(QStringLiteral("supportedTargets")).isArray());
            QVERIFY(node.value(QStringLiteral("supportedTargets")).toArray().contains(QStringLiteral("org.blueprint.qt/widgets")));
            QCOMPARE(node.value(QStringLiteral("category")).toString(), node.value(QStringLiteral("pluginId")).toString());
            if (node.value(QStringLiteral("typeId")).toString() == QStringLiteral("org.blueprint.qt/start")) {
                foundStart = true;
                QCOMPARE(node.value(QStringLiteral("displayName")).toString(), QStringLiteral("Start"));
                QCOMPARE(node.value(QStringLiteral("pluginId")).toString(), QStringLiteral("org.blueprint.qt"));
            }
        }
        QVERIFY(foundStart);

        QTemporaryDir project;
        QVERIFY(project.isValid());
        reader.createProject(project.path(), QStringLiteral("qt-created"), QStringLiteral("Qt Created"),
                             QStringLiteral("org.blueprint.qt/widgets"), registry);
        QVERIFY(waitForSignal(done, 2));
        QVERIFY2(done.at(1).at(1).toString().isEmpty(), qPrintable(done.at(1).at(1).toString()));
        const auto created = done.at(1).at(0).toJsonObject();
        QCOMPARE(created.value(QStringLiteral("operation")).toString(), QStringLiteral("create"));
        QCOMPARE(created.value(QStringLiteral("writable")).toBool(), true);
        const auto createResult = created.value(QStringLiteral("result")).toObject();
        QCOMPARE(createResult.value(QStringLiteral("status")).toString(), QStringLiteral("loaded"));
        const auto createdRead = created.value(QStringLiteral("readResult")).toObject();
        QCOMPARE(createdRead.value(QStringLiteral("status")).toString(), QStringLiteral("read"));
        QCOMPARE(createdRead.value(QStringLiteral("semanticValid")).toBool(), true);
        QCOMPARE(created.value(QStringLiteral("editTargets")).toObject().value(QStringLiteral("projectName")).toString(), QStringLiteral("Qt Created"));
        const auto createdDocument = createdRead.value(QStringLiteral("document")).toObject();
        QCOMPARE(createdDocument.value(QStringLiteral("projectId")).toString(), QStringLiteral("qt-created"));
        QCOMPARE(createdDocument.value(QStringLiteral("projectName")).toString(), QStringLiteral("Qt Created"));
        const auto units = createdDocument.value(QStringLiteral("units")).toArray();
        QCOMPARE(units.size(), 1);
        QCOMPARE(units.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("main"));
        QCOMPARE(units.at(0).toObject().value(QStringLiteral("targetId")).toString(), QStringLiteral("org.blueprint.qt/widgets"));
        QCOMPARE(units.at(0).toObject().value(QStringLiteral("pluginId")).toString(), QStringLiteral("org.blueprint.qt"));
        QVERIFY(units.at(0).toObject().value(QStringLiteral("settings")).toObject().isEmpty());
        QVERIFY(createdDocument.value(QStringLiteral("nodes")).toArray().isEmpty());
        QVERIFY(createdDocument.value(QStringLiteral("edges")).toArray().isEmpty());
        QVERIFY(createdDocument.value(QStringLiteral("channels")).toArray().isEmpty());
        QVERIFY(createdDocument.value(QStringLiteral("driverBindings")).toArray().isEmpty());
        const QByteArray createdBytes = read(project.filePath(QStringLiteral("blueprint.json")));
        QCOMPARE(createResult.value(QStringLiteral("sha256")).toString(), sha256(createdBytes));

        // A second create into the same directory never overwrites the project.
        reader.createProject(project.path(), QStringLiteral("other"), QStringLiteral("Other"),
                             QStringLiteral("org.blueprint.qt/widgets"), registry);
        QVERIFY(waitForSignal(done, 3));
        const auto conflict = done.at(2).at(0).toJsonObject();
        QCOMPARE(conflict.value(QStringLiteral("operation")).toString(), QStringLiteral("create"));
        QCOMPARE(conflict.value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
        QCOMPARE(conflict.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(), QStringLiteral("CONFLICT"));
        QCOMPARE(conflict.value(QStringLiteral("result")).toObject().value(QStringLiteral("writeState")).toString(), QStringLiteral("not-written"));
        QCOMPARE(read(project.filePath(QStringLiteral("blueprint.json"))), createdBytes);

        QTemporaryDir copy;
        QVERIFY(copy.isValid());
        const QByteArray sourceText = blueprintText();
        reader.saveAs(copy.path(), QString::fromUtf8(sourceText), registry);
        QVERIFY(waitForSignal(done, 4));
        QVERIFY2(done.at(3).at(1).toString().isEmpty(), qPrintable(done.at(3).at(1).toString()));
        const auto saved = done.at(3).at(0).toJsonObject();
        QCOMPARE(saved.value(QStringLiteral("operation")).toString(), QStringLiteral("save-as"));
        QCOMPARE(saved.value(QStringLiteral("writable")).toBool(), true);
        QCOMPARE(saved.value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("loaded"));
        QCOMPARE(saved.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("sourceText")).toString(), QString::fromUtf8(sourceText));
        QCOMPARE(saved.value(QStringLiteral("editTargets")).toObject().value(QStringLiteral("projectName")).toString(), QStringLiteral("P2B Qt Runtime"));
        QCOMPARE(read(copy.filePath(QStringLiteral("blueprint.json"))), sourceText);

        reader.saveAs(copy.path(), QString::fromUtf8(sourceText), registry);
        QVERIFY(waitForSignal(done, 5));
        const auto saveConflict = done.at(4).at(0).toJsonObject();
        QCOMPARE(saveConflict.value(QStringLiteral("operation")).toString(), QStringLiteral("save-as"));
        QCOMPARE(saveConflict.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(), QStringLiteral("CONFLICT"));
        QCOMPARE(read(copy.filePath(QStringLiteral("blueprint.json"))), sourceText);
    }

    void readerRejectsMalformedLifecycleReplies() {
        QTemporaryDir runtime;
        QVERIFY(runtime.isValid());
        const QByteArray script =
            "let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>{"
            "const r=JSON.parse(s);"
            "if(r.operation==='catalog')process.stdout.write(JSON.stringify({protocolVersion:2,requestId:r.requestId,operation:'catalog',canGenerate:false,result:{status:'catalog',targets:[],nodes:[{typeId:'x/y',displayName:'Y',category:'x',pluginId:'x'}]}}));"
            "else process.stdout.write(JSON.stringify({protocolVersion:2,requestId:r.requestId,operation:r.operation,canGenerate:false,writable:true,editTargets:{projectName:'',nodes:[]},readResult:{status:'read'},result:{status:'saved',canGenerate:false}}));"
            "});";
        write(runtime.filePath(QStringLiteral("malformed-lifecycle.cjs")), script);
        BlueprintV2Reader reader;
        reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), runtime.filePath(QStringLiteral("malformed-lifecycle.cjs")));
        QSignalSpy done(&reader, &BlueprintV2Reader::finished);
        const QJsonObject registry{{QStringLiteral("descriptors"), QJsonArray()}, {QStringLiteral("trustedLocks"), QJsonArray()}};
        reader.catalog(registry);
        QVERIFY(waitForSignal(done, 1, 4000));
        QVERIFY(done.at(0).at(0).toJsonObject().isEmpty());
        QVERIFY(!done.at(0).at(1).toString().isEmpty());
        reader.createProject(runtime.path(), QStringLiteral("p"), QStringLiteral("P"), QStringLiteral("t"), registry);
        QVERIFY(waitForSignal(done, 2, 4000));
        QVERIFY(done.at(1).at(0).toJsonObject().isEmpty());
        QVERIFY(!done.at(1).at(1).toString().isEmpty());
        reader.saveAs(runtime.path(), QStringLiteral("{}"), registry);
        QVERIFY(waitForSignal(done, 3, 4000));
        QVERIFY(done.at(2).at(0).toJsonObject().isEmpty());
        QVERIFY(!done.at(2).at(1).toString().isEmpty());
    }

    void projectDialogSuggestsPortableIdsAndKeepsManualEdits() {
        BlueprintV2ProjectDialog dialog;
        auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
        auto *id = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectIdEdit"));
        QVERIFY(name && id);
        name->setText(QStringLiteral("  Serial / Monitor 2  "));
        const QString suggestion = dialog.projectId();
        QVERIFY(suggestion.startsWith(QStringLiteral("serial-monitor-2-")));
        const QString suffix = suggestion.section(QLatin1Char('-'), -1);
        QVERIFY(!suffix.isEmpty());

        const auto chinese = QStringLiteral("\u6e29\u5ea6\u91c7\u96c6");
        name->setText(chinese);
        QCOMPARE(dialog.projectName(), chinese);
        QVERIFY(QRegularExpression(QStringLiteral("^[a-z][a-z0-9-]*$")).match(dialog.projectId()).hasMatch());
        QVERIFY(dialog.projectId().endsWith(suffix));
        BlueprintV2ProjectDialog another;
        auto *anotherName = another.findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
        QVERIFY(anotherName);
        anotherName->setText(chinese);
        QVERIFY(another.projectId() != dialog.projectId());

        id->selectAll();
        QTest::keyClicks(id, "chosen-id");
        name->clear();
        name->setText(QStringLiteral("Renamed"));
        QCOMPARE(dialog.projectId(), QStringLiteral("chosen-id"));
    }

    void projectDialogCreatesWithBuiltInQtByDefault() {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        BlueprintV2ProjectDialog dialog;
        configure(dialog);
        auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
        auto *directory = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectDirectoryEdit"));
        auto *source = dialog.findChild<QComboBox *>(QStringLiteral("v2ProjectLibrarySource"));
        auto *bundlePath = dialog.findChild<QLineEdit *>(QStringLiteral("v2TrustedBundleEdit"));
        auto *nodes = dialog.findChild<QListWidget *>(QStringLiteral("v2ProjectCatalogNodes"));
        auto *create = dialog.findChild<QPushButton *>(QStringLiteral("v2ProjectDialogAcceptButton"));
        QVERIFY(name && directory && source && bundlePath && nodes && create);
        dialog.show();
        QCOMPARE(source->currentData().toString(), QStringLiteral("builtin"));
        QVERIFY(!bundlePath->isVisible());
        name->setText(QStringLiteral("My First Project"));
        directory->setText(project.path());
        QVERIFY(waitUntil([&] { return create->isEnabled(); }));
        QCOMPARE(dialog.targetId(), QStringLiteral("org.blueprint.qt/widgets"));
        QCOMPARE(nodes->count(), 17);
        const auto builtIn = QJsonDocument::fromJson(read(BlueprintV2ProjectDialog::pipelineBundlePath())).object();
        QVERIFY(!builtIn.isEmpty());
        QCOMPARE(dialog.registry(), builtIn);
        // New nodes need the editor's property defaults, absent from the offline generation fixture.
        const auto descriptors = builtIn.value(QStringLiteral("descriptors")).toArray();
        QVERIFY(!descriptors.isEmpty());
        const auto definitions = descriptors.first().toObject().value(QStringLiteral("nodeDefinitions")).toArray();
        QCOMPARE(definitions.size(), nodes->count());
        for (const auto &entry : definitions) {
            const auto schema = entry.toObject().value(QStringLiteral("propertiesSchema")).toObject();
            const auto nameSchema = schema.value(QStringLiteral("properties")).toObject().value(QStringLiteral("name")).toObject();
            QVERIFY(!nameSchema.value(QStringLiteral("default")).toString().isEmpty());
        }
        create->click();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(QDir(project.path()).isEmpty());

        BlueprintV2Reader reader;
        configure(reader);
        QSignalSpy done(&reader, &BlueprintV2Reader::finished);
        reader.createProject(dialog.directory(), dialog.projectId(), dialog.projectName(), dialog.targetId(), dialog.registry());
        QVERIFY(waitForSignal(done, 1));
        QVERIFY2(done.at(0).at(1).toString().isEmpty(), qPrintable(done.at(0).at(1).toString()));
        const auto reply = done.at(0).at(0).toJsonObject();
        QVERIFY(reply.value(QStringLiteral("writable")).toBool());
        QVERIFY(reply.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("semanticValid")).toBool());
        QVERIFY(!read(project.filePath(QStringLiteral("blueprint.json"))).isEmpty());
        QVERIFY(!QFile::exists(project.filePath(QStringLiteral("trust.json"))));
    }

    void projectDialogKeepsInvalidInputOpen() {
        QTemporaryDir project;
        QTemporaryDir occupied;
        QVERIFY(project.isValid() && occupied.isValid());
        const auto existing = occupied.filePath(QStringLiteral("blueprint.json"));
        write(existing, QByteArrayLiteral("keep"));
        BlueprintV2ProjectDialog dialog;
        configure(dialog);
        auto *directory = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectDirectoryEdit"));
        auto *id = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectIdEdit"));
        auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
        auto *source = dialog.findChild<QComboBox *>(QStringLiteral("v2ProjectLibrarySource"));
        auto *trust = dialog.findChild<QLineEdit *>(QStringLiteral("v2TrustedBundleEdit"));
        auto *targets = dialog.findChild<QComboBox *>(QStringLiteral("v2ProjectTargetCombo"));
        auto *create = dialog.findChild<QPushButton *>(QStringLiteral("v2ProjectDialogAcceptButton"));
        QVERIFY(directory && id && name && source && trust && targets && create);
        const QString trustPath = QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(QStringLiteral("trust.json"));
        directory->setText(project.path());
        id->setText(QStringLiteral("project 1"));
        name->setText(QStringLiteral("  Project One  "));
        source->setCurrentIndex(source->findData(QStringLiteral("external")));
        trust->setText(trustPath);
        dialog.show();
        QVERIFY(!trust->isVisible());
        dialog.findChild<QPushButton *>("v2ProjectAdvanced")->click();
        auto *folder = dialog.findChild<QLineEdit *>("v2ProjectFolderEdit");
        QVERIFY(folder && trust->isVisible());
        QVERIFY(!create->isEnabled());
        folder->setText("Project One");
        folder->setModified(true);
        QVERIFY(waitUntil([&] { return create->isEnabled(); }));
        QSignalSpy accepted(&dialog, &QDialog::accepted);
        const auto checkBlocked = [&] {
            QVERIFY(!create->isEnabled());
            dialog.accept();
            QVERIFY(dialog.isVisible());
            QCOMPARE(accepted.count(), 0);
            QCOMPARE(trust->text(), trustPath);
            QCOMPARE(dialog.registry(), bundle());
        };
        for (auto *field : {directory, id, name}) {
            const QString original = field->text();
            for (const auto &blank : {QString(), QStringLiteral(" \t ")}) {
                field->setText(blank);
                checkBlocked();
                QCOMPARE(field->text(), blank);
            }
            field->setText(original);
            QVERIFY(create->isEnabled());
        }
        for (const auto &path : {QStringLiteral("relative"), project.filePath(QStringLiteral("missing")),
                                 existing, occupied.path()}) {
            directory->setText(path);
            checkBlocked();
            QCOMPARE(dialog.directory(), path);
        }
        QCOMPARE(read(existing), QByteArrayLiteral("keep"));
        directory->setText(project.path());
        targets->setCurrentIndex(-1);
        checkBlocked();
        targets->addItem(QStringLiteral("No target"), QStringLiteral("   "));
        targets->setCurrentIndex(targets->count() - 1);
        checkBlocked();
        targets->setCurrentIndex(0);
        QVERIFY(create->isEnabled());
        // The directory may have changed after the button was enabled.
        QVERIFY(QDir(project.path()).mkdir("Project One"));
        create->click();
        checkBlocked();
        QTemporaryDir replacement;
        QVERIFY(replacement.isValid());
        directory->setText(replacement.path());
        QVERIFY(create->isEnabled());
        QCOMPARE(dialog.projectId(), QStringLiteral("project 1"));
        QCOMPARE(dialog.projectName(), QStringLiteral("  Project One  "));
        QCOMPARE(dialog.targetId(), QStringLiteral("org.blueprint.qt/widgets"));
        create->click();
        QCOMPARE(accepted.count(), 1);
    }

    void projectDialogRechecksSameDirectoryOnReturn() {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        BlueprintV2ProjectDialog dialog;
        configure(dialog);
        auto *directory = dialog.findChild<QLineEdit *>("v2ProjectDirectoryEdit");
        auto *name = dialog.findChild<QLineEdit *>("v2ProjectNameEdit");
        auto *id = dialog.findChild<QLineEdit *>("v2ProjectIdEdit");
        auto *create = dialog.findChild<QPushButton *>("v2ProjectDialogAcceptButton");
        QVERIFY(directory && name && id && create);
        dialog.show();
        name->setText("My Project");
        id->setText("chosen-id");
        directory->setText(project.path());
        QVERIFY(waitUntil([&] { return create->isEnabled(); }));

        const auto returnToDialog = [&] {
            QEvent activate(QEvent::WindowActivate);
            QCoreApplication::sendEvent(&dialog, &activate);
        };
        auto *hint = dialog.findChild<QLabel *>("v2ProjectLocation");
        QVERIFY(hint && hint->isVisible());
        const auto destination = project.filePath("My Project");
        QCOMPARE(dialog.folderName(), QStringLiteral("My Project"));
        const auto location = hint->text();
        QVERIFY(location.contains(QDir::toNativeSeparators(destination)));

        // A sibling file is harmless. Only the proposed destination must be new.
        const auto hidden = project.filePath(".hidden");
        write(hidden, "keep");
        QVERIFY(QDir().mkdir(destination));
        returnToDialog();
        QVERIFY(!create->isEnabled());
        QVERIFY(!hint->text().isEmpty() && hint->text() != location);
        QVERIFY(QDir().rmdir(destination));
        returnToDialog();
        QVERIFY(create->isEnabled());
        QCOMPARE(hint->text(), location);
        QCOMPARE(dialog.directory(), project.path());
        QCOMPARE(dialog.projectName(), QStringLiteral("My Project"));
        QCOMPARE(dialog.projectId(), QStringLiteral("chosen-id"));
        QCOMPARE(dialog.targetId(), QStringLiteral("org.blueprint.qt/widgets"));

        // The first activation after a failed creation must still show the reason.
        const auto creationError = QStringLiteral("Cannot create the project folder.");
        dialog.showCreationError(creationError);
        returnToDialog();
        QCOMPARE(hint->text(), creationError);

        const auto missing = project.filePath("child");
        directory->setText(missing);
        QVERIFY(!create->isEnabled());
        QVERIFY(!hint->text().isEmpty() && hint->text() != creationError);
        QVERIFY(QDir().mkdir(missing));
        returnToDialog();
        QVERIFY(create->isEnabled());
        QCOMPARE(dialog.directory(), missing);
        QVERIFY(hint->text().contains(QDir::toNativeSeparators(QDir(missing).filePath("My Project"))));
        create->click();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(QDir(missing).isEmpty());
        QCOMPARE(read(hidden), QByteArray("keep"));
    }

    void projectDialogKeepsExactExternalBundlePath() {
        QTemporaryDir project, libraries;
        QVERIFY(project.isValid() && libraries.isValid());
        const auto valid = QJsonDocument(bundle()).toJson();
        const auto invalidPath = libraries.filePath(QStringLiteral("trust.json\u3000"));
        const auto validPath = libraries.filePath(QStringLiteral("other.json\u3000"));
        write(libraries.filePath(QStringLiteral("trust.json")), valid);
        write(invalidPath, QByteArrayLiteral("invalid JSON"));
        write(validPath, valid);

        BlueprintV2ProjectDialog dialog;
        configure(dialog);
        auto *directory = dialog.findChild<QLineEdit *>("v2ProjectDirectoryEdit");
        auto *name = dialog.findChild<QLineEdit *>("v2ProjectNameEdit");
        auto *source = dialog.findChild<QComboBox *>("v2ProjectLibrarySource");
        auto *trust = dialog.findChild<QLineEdit *>("v2TrustedBundleEdit");
        auto *status = dialog.findChild<QLabel *>("v2ProjectCatalogStatus");
        auto *create = dialog.findChild<QPushButton *>("v2ProjectDialogAcceptButton");
        QVERIFY(directory && name && source && trust && status && create);
        directory->setText(project.path());
        name->setText(QStringLiteral("Exact paths"));
        source->setCurrentIndex(source->findData(QStringLiteral("external")));
        trust->setText(invalidPath);
        QVERIFY(waitUntil([&] {
            return create->isEnabled() || status->text().contains(QStringLiteral("Invalid trusted declaration bundle JSON"));
        }));
        QVERIFY(!create->isEnabled());
        QVERIFY(dialog.targetId().isEmpty());
        QVERIFY(dialog.registry().value(QStringLiteral("trustedLocks")).toArray().isEmpty());
        QCOMPARE(trust->text(), invalidPath);

        trust->setText(validPath);
        QVERIFY(waitUntil([&] { return create->isEnabled(); }));
        QCOMPARE(dialog.registry(), bundle());
        QCOMPARE(trust->text(), validPath);

        // No file at the exact path. Do not fall back to the valid trust.json.
        const auto missingPath = libraries.filePath(QStringLiteral("trust.json\u3000\u3000"));
        trust->setText(missingPath);
        QVERIFY(waitUntil([&] {
            return create->isEnabled() || status->text().contains(QStringLiteral("Check the full path"));
        }));
        QVERIFY(!create->isEnabled());
        QVERIFY(dialog.targetId().isEmpty());
        QVERIFY(dialog.registry().value(QStringLiteral("trustedLocks")).toArray().isEmpty());
        QCOMPARE(trust->text(), missingPath);
    }

    void projectDialogUsesOwnReaderCatalogAndBundle() {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        BlueprintV2ProjectDialog dialog;
        configure(dialog);
        auto *directory = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectDirectoryEdit"));
        auto *projectId = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectIdEdit"));
        auto *projectName = dialog.findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
        auto *source = dialog.findChild<QComboBox *>(QStringLiteral("v2ProjectLibrarySource"));
        auto *bundlePath = dialog.findChild<QLineEdit *>(QStringLiteral("v2TrustedBundleEdit"));
        auto *targets = dialog.findChild<QComboBox *>(QStringLiteral("v2ProjectTargetCombo"));
        auto *nodes = dialog.findChild<QListWidget *>(QStringLiteral("v2ProjectCatalogNodes"));
        auto *status = dialog.findChild<QLabel *>(QStringLiteral("v2ProjectCatalogStatus"));
        auto *accept = dialog.findChild<QPushButton *>(QStringLiteral("v2ProjectDialogAcceptButton"));
        QVERIFY(directory && projectId && projectName && source && bundlePath && targets && nodes && status && accept);

        // Switching away from a loaded library immediately invalidates the old target and trust.
        QVERIFY(waitUntil([&] { return targets->count() == 1; }));
        source->setCurrentIndex(source->findData(QStringLiteral("none")));
        QCOMPARE(source->currentData().toString(), QStringLiteral("none"));
        QVERIFY(dialog.targetId().isEmpty());
        QCOMPARE(nodes->count(), 0);
        QVERIFY(dialog.registry().value(QStringLiteral("trustedLocks")).toArray().isEmpty());
        QVERIFY(waitUntil([&] { return targets->count() == 0 && status->text().contains(QStringLiteral("No trusted targets")); }, 20000));
        QVERIFY(!accept->isEnabled());

        directory->setText(project.path());
        projectId->setText(QStringLiteral("dialog-project"));
        source->setCurrentIndex(source->findData(QStringLiteral("external")));
        bundlePath->setText(QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(QStringLiteral("trust.json")));

        QVERIFY(waitUntil([&] { return targets->count() == 1 && nodes->count() == 4; }, 20000));
        projectName->setText(QStringLiteral("   "));
        QVERIFY(!accept->isEnabled());
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        projectName->setText(QStringLiteral("Dialog Project"));
        QCOMPARE(dialog.directory(), project.path());
        QCOMPARE(dialog.projectId(), QStringLiteral("dialog-project"));
        QCOMPARE(dialog.projectName(), QStringLiteral("Dialog Project"));
        QCOMPARE(dialog.targetId(), QStringLiteral("org.blueprint.qt/widgets"));
        QCOMPARE(dialog.registry(), bundle());
        QVERIFY(accept->isEnabled());
        QCOMPARE(nodes->item(0)->data(Qt::UserRole).toString().isEmpty(), false);
        bool foundStart = false;
        for (int i = 0; i < nodes->count(); ++i) {
            if (nodes->item(i)->data(Qt::UserRole).toString() == QStringLiteral("org.blueprint.qt/start")) {
                foundStart = true;
                QCOMPARE(nodes->item(i)->data(Qt::UserRole + 1).toString(), QStringLiteral("org.blueprint.qt"));
                QVERIFY(nodes->item(i)->data(Qt::UserRole + 3).toStringList().contains(QStringLiteral("org.blueprint.qt/widgets")));
            }
        }
        QVERIFY(foundStart);
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));

        // An unreadable/invalid bundle clears the catalog and keeps Create disabled.
        QTemporaryDir declarations;
        QVERIFY(declarations.isValid());
        const QString invalidBundle = declarations.filePath(QStringLiteral("invalid.json"));
        write(invalidBundle, QByteArrayLiteral("{\"descriptors\":"));
        bundlePath->setText(invalidBundle);
        QVERIFY(!accept->isEnabled());
        QVERIFY(dialog.targetId().isEmpty());
        QCOMPARE(dialog.registry().value(QStringLiteral("trustedLocks")).toArray().size(), 0);
        QVERIFY(waitUntil([&] {
            return status->text().contains(QStringLiteral("Catalog unavailable")) && targets->count() == 0 && !accept->isEnabled();
        }, 20000));
        QCOMPARE(dialog.registry().value(QStringLiteral("descriptors")).toArray().size(), 0);
        QCOMPARE(dialog.registry().value(QStringLiteral("trustedLocks")).toArray().size(), 0);

        // A stale external path must never override the explicitly selected built-in library.
        source->setCurrentIndex(source->findData(QStringLiteral("builtin")));
        QVERIFY(waitUntil([&] { return accept->isEnabled(); }));
        const auto pipeline = QJsonDocument::fromJson(read(BlueprintV2ProjectDialog::pipelineBundlePath())).object();
        QCOMPARE(dialog.registry(), pipeline);
        QCOMPARE(BlueprintV2ProjectDialog::builtInBundleFor(pipeline["trustedLocks"].toArray()),
                 BlueprintV2ProjectDialog::pipelineBundlePath());
        source->setCurrentIndex(source->findData(QStringLiteral("original")));
        QVERIFY(waitUntil([&] { return accept->isEnabled() && nodes->count() == 4; }));
        const auto original = QJsonDocument::fromJson(read(BlueprintV2ProjectDialog::builtInBundlePath())).object();
        QCOMPARE(dialog.registry(), original);
        QCOMPARE(BlueprintV2ProjectDialog::builtInBundleFor(original["trustedLocks"].toArray()),
                 BlueprintV2ProjectDialog::builtInBundlePath());
        auto modified = pipeline["trustedLocks"].toArray();
        auto pin = modified.first().toObject();
        pin["sha256"] = QString(64, 'a');
        modified.replace(0, pin);
        QVERIFY(BlueprintV2ProjectDialog::builtInBundleFor(modified) != BlueprintV2ProjectDialog::pipelineBundlePath());
    }
};

QTEST_MAIN(BlueprintV2ProjectTest)
#include "tst_blueprint_v2_project.moc"
