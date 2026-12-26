#include "app/node_template_dialog.h"

#include <QComboBox>
#include <QSignalBlocker>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QJsonDocument>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
QLabel *label(QWidget *parent, const QString &text = {})
{
    auto *result = new QLabel(parent);
    result->setTextFormat(Qt::PlainText);
    result->setWordWrap(true);
    result->setText(text);
    return result;
}

QPushButton *button(QWidget *parent, const QString &text, const QString &name)
{
    auto *result = new QPushButton(text, parent);
    result->setObjectName(name);
    result->setAutoDefault(false);
    return result;
}

QString title(const QJsonObject &entry)
{
    return QStringLiteral("%1 · %2").arg(entry["name"].toString(), entry["version"].toString());
}

QString summary(const QJsonObject &entry, bool showAll = false)
{
    const auto nodes = entry["nodes"].toArray();
    const auto edges = entry["edges"].toArray();
    QStringList lines{NodeTemplateDialog::tr("%1 nodes · %2 internal connections").arg(nodes.size()).arg(edges.size())};
    if (!entry["description"].toString().isEmpty()) lines << entry["description"].toString();
    for (const auto &item : nodes) {
        const auto node = item.toObject();
        lines << QStringLiteral("%1   %2   %3").arg(node["id"].toString(),
            node["properties"].toObject()["name"].toString(), node["typeId"].toString());
        const auto props = node["properties"].toObject();
        const auto parameters = node["parameters"].toArray();
        for (auto it = props.begin(); it != props.end(); ++it) {
            if ((!showAll && parameters.contains(it.key())) || it.key() == "name") continue;
            const auto encoded = QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact);
            const auto display = it.value().isString() ? it.value().toString() : QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
            lines << QStringLiteral("    %1 = %2").arg(it.key() == "description" ? NodeTemplateDialog::tr("Description") : it.key(), display);
        }
    }
    for (const auto &item : edges) {
        const auto edge = item.toObject();
        const auto from = edge["from"].toObject(), to = edge["to"].toObject();
        lines << QStringLiteral("    %1.%2 → %3.%4").arg(from["nodeId"].toString(), from["portId"].toString(),
                                                          to["nodeId"].toString(), to["portId"].toString());
    }
    QStringList dependencies;
    for (const auto &item : entry["dependencies"].toArray())
        dependencies << item.toObject()["pluginId"].toString() + ' ' + item.toObject()["version"].toString();
    lines << NodeTemplateDialog::tr("Requires %1").arg(dependencies.join(", "));
    return lines.join('\n');
}

QString reconnectHint(const QJsonObject &entry)
{
    QStringList ports;
    for (const auto &value : entry["reconnect"].toArray()) {
        const auto port = value.toObject();
        ports << QStringLiteral("%1.%2").arg(port["nodeId"].toString(), port["portId"].toString());
    }
    if (ports.isEmpty()) return {};
    ports.removeDuplicates();
    return NodeTemplateDialog::tr("Reconnect these ports manually after insertion: %1").arg(ports.join(", "));
}

// Only scalar properties become controls. Keys and original JSON types are
// bound to the row, so localized labels and number-like strings stay distinct.
void populate(QTableWidget *table, const QJsonObject &entry, bool editing)
{
    table->setRowCount(0);
    table->setColumnCount(2);
    table->setHorizontalHeaderLabels({editing ? NodeTemplateDialog::tr("Expose parameter") : NodeTemplateDialog::tr("Parameter"),
                                      editing ? NodeTemplateDialog::tr("Default value") : NodeTemplateDialog::tr("Value for this copy")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 165);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    const auto nodes = entry["nodes"].toArray();
    for (int i = 0; i < nodes.size(); ++i) {
        const auto node = nodes.at(i).toObject();
        const auto props = node["properties"].toObject();
        const auto params = node["parameters"].toArray();
        for (auto it = props.begin(); it != props.end(); ++it) {
            const auto key = it.key();
            const auto value = it.value();
            if ((!editing && !params.contains(key)) || value.isNull()) continue;
            const auto row = table->rowCount();
            table->insertRow(row);
            auto caption = key;
            if (key == "name") caption = NodeTemplateDialog::tr("Name");
            if (key == "description") caption = NodeTemplateDialog::tr("Description");
            auto *item = new QTableWidgetItem(node["id"].toString() + " · " + caption);
            item->setData(Qt::UserRole, i);
            item->setData(Qt::UserRole + 1, key);
            item->setFlags(Qt::ItemIsEnabled | (editing ? Qt::ItemIsUserCheckable : Qt::NoItemFlags));
            if (editing) item->setCheckState(params.contains(key) ? Qt::Checked : Qt::Unchecked);
            table->setItem(row, 0, item);
            QWidget *control;
            if (value.isBool()) {
                auto *choice = new QComboBox(table);
                choice->addItems({NodeTemplateDialog::tr("Off"), NodeTemplateDialog::tr("On")});
                choice->setCurrentIndex(value.toBool() ? 1 : 0);
                control = choice;
            } else if (value.isString() && (value.toString().contains('\n') || value.toString().size() > 80)) {
                auto *longText = new QPlainTextEdit(value.toString(), table);
                longText->setTabChangesFocus(true);
                longText->document()->setModified(false);
                table->setRowHeight(row, 72);
                control = longText;
            } else {
                auto *line = new QLineEdit(table);
                line->setMaxLength(16384);
                line->setText(value.isString() ? value.toString() : QString::number(value.toDouble(), 'g', 17));
                control = line;
            }
            control->setAccessibleName(item->text());
            table->setCellWidget(row, 1, control);
        }
    }
}

bool collect(QTableWidget *table, QJsonObject &entry, bool editing, QString &error)
{
    auto nodes = entry["nodes"].toArray();
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto *item = table->item(row, 0);
        const auto index = item->data(Qt::UserRole).toInt();
        const auto key = item->data(Qt::UserRole + 1).toString();
        auto node = nodes.at(index).toObject();
        auto props = node["properties"].toObject();
        QWidget *control = table->cellWidget(row, 1);
        if (const auto *choice = qobject_cast<QComboBox *>(control)) {
            props[key] = (choice->currentIndex() == 1);
        } else if (const auto *longText = qobject_cast<QPlainTextEdit *>(control)) {
            if (longText->document()->isModified()) props[key] = longText->toPlainText();
        } else {
            const auto value = qobject_cast<QLineEdit *>(control)->text();
            if (props[key].isDouble()) {
                bool ok = false;
                const auto numeric = value.toDouble(&ok);
                if (!ok || !qIsFinite(numeric)) {
                    error = NodeTemplateDialog::tr("Enter a number for %1.").arg(item->text());
                    control->setFocus();
                    return false;
                }
                props[key] = numeric;
            } else {
                props[key] = value;
            }
        }
        node["properties"] = props;
        if (editing) {
            auto params = node["parameters"].toArray();
            if (item->checkState() == Qt::Checked) {
                if (!params.contains(key)) params.append(key);
            } else {
                for (int j = 0; j < params.size(); ++j)
                    if (params.at(j) == key) { params.removeAt(j); break; }
            }
            node["parameters"] = params;
        }
        nodes[index] = node;
    }
    entry["nodes"] = nodes;
    return NodeTemplates::validate(entry, error);
}
} // namespace

NodeTemplateDialog::NodeTemplateDialog(const NodeTemplates::Context &context, const QVector<int> &selection,
                                       const QHash<QString, QPointF> &positions, QWidget *parent,
                                       const QString &storageDirectory)
    : QDialog(parent), m_context(context), m_library(storageDirectory)
{
    setWindowTitle(tr("Template library"));
    setObjectName("nodeTemplateDialog");
    resize(880, 540);
    auto *root = new QVBoxLayout(this);
    auto *header = new QHBoxLayout;
    auto *save = button(this, tr("Save selection…"), "templateSaveSelection");
    connect(save, &QPushButton::clicked, this, &NodeTemplateDialog::saveSelection);
    header->addWidget(save);
    header->addWidget(label(this, tr("Keep a node or group here for reuse across projects.")), 1);
    root->addLayout(header);

    auto *columns = new QHBoxLayout;
    auto *left = new QVBoxLayout;
    m_filter = new QLineEdit(this);
    m_filter->setClearButtonEnabled(true);
    m_filter->setObjectName("templateSearch");
    m_filter->setPlaceholderText(tr("Search name, category or content"));
    left->addWidget(m_filter);
    m_list = new QListWidget(this);
    m_list->setObjectName("templateList");
    m_list->setSpacing(3);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideRight);
    left->addWidget(m_list, 1);
    auto *manage = new QHBoxLayout;
    auto *load = button(this, tr("Import…"), "templateImport");
    m_export = button(this, tr("Export…"), "templateExport");
    m_remove = button(this, tr("Remove…"), "templateRemove");
    m_remove->setProperty("role", "danger");
    connect(load, &QPushButton::clicked, this, &NodeTemplateDialog::importFile);
    connect(m_export, &QPushButton::clicked, this, &NodeTemplateDialog::exportFile);
    connect(m_remove, &QPushButton::clicked, this, &NodeTemplateDialog::removeVersion);
    for (auto *action : {load, m_export, m_remove}) manage->addWidget(action);
    left->addLayout(manage);
    columns->addLayout(left, 2);

    auto *right = new QVBoxLayout;
    m_title = label(this);
    m_title->setWordWrap(false);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto font = m_title->font();
    font.setBold(true);
    m_title->setFont(font);
    right->addWidget(m_title);
    m_summary = new QPlainTextEdit(this);
    m_summary->setReadOnly(true);
    m_summary->setObjectName("templateSummary");
    right->addWidget(m_summary, 3);
    m_parameters = new QTableWidget(this);
    m_parameters->setObjectName("templateParameters");
    right->addWidget(m_parameters, 4);
    columns->addLayout(right, 3);
    root->addLayout(columns, 1);

    m_message = label(this);
    m_message->setObjectName("templateMessage");
    root->addWidget(m_message);
    auto *actions = new QHBoxLayout;
    m_copy = button(this, tr("Save as new version…"), "templateVersion");
    connect(m_copy, &QPushButton::clicked, this, [this] { editCopy(current(), true); });
    actions->addWidget(m_copy);
    actions->addStretch();
    m_insert = button(this, tr("Insert copy"), "templateInsert");
    m_insert->setProperty("role", "primary");
    auto *close = button(this, tr("Close"), "templateClose");
    connect(m_insert, &QPushButton::clicked, this, &NodeTemplateDialog::insert);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    actions->addWidget(m_insert);
    actions->addWidget(close);
    root->addLayout(actions);

    m_selection = NodeTemplates::capture(context, selection, positions, m_captureError);
    save->setEnabled(!m_selection.isEmpty());
    save->setToolTip(m_selection.isEmpty() ? m_captureError : tr("Save selected nodes and their internal connections"));
    save->setAccessibleDescription(save->toolTip());
    connect(m_filter, &QLineEdit::textChanged, this, [this] { refresh(currentIndex()); });
    m_filter->installEventFilter(this);
    m_list->installEventFilter(this);
    connect(m_list, &QListWidget::currentRowChanged, this, &NodeTemplateDialog::showVersion);
    connect(m_list, &QListWidget::itemDoubleClicked, this, &NodeTemplateDialog::insert);
    QString error;
    if (!m_library.open(error)) {
        m_selection = {};
        m_captureError = error;
        save->setEnabled(false);
        load->setEnabled(false);
        m_filter->setEnabled(false);
        showVersion();
        message(error);
        return;
    }
    refresh();
    m_filter->setFocus();
}

bool NodeTemplateDialog::eventFilter(QObject *watched, QEvent *event)
{
    // Enter may just commit an IME candidate. Match the node library's
    // explicit, unmodified shortcut and do not insert on key repeat.
    if (event->type() == QEvent::InputMethod) {
        m_composing = !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
    } else if (event->type() == QEvent::FocusOut) {
        m_composing = false;
    } else if (event->type() == QEvent::KeyPress && !m_composing) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && !key->isAutoRepeat()) {
            if (watched == m_list || m_list->count() == 1) insert();
            else if (m_list->count() > 1) m_list->setFocus();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

int NodeTemplateDialog::currentIndex() const
{
    return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toInt() : -1;
}

QJsonObject NodeTemplateDialog::current() const
{
    return m_library.entries().at(currentIndex()).toObject();
}

void NodeTemplateDialog::message(const QString &text)
{
    m_message->setText(fontMetrics().elidedText(text, Qt::ElideRight, qMax(300, width() - 60)));
    m_message->setAccessibleDescription(text);
    m_message->setToolTip(text.isEmpty() ? QString() : Qt::convertFromPlainText(text));
}

void NodeTemplateDialog::refresh(int preferred)
{
    const QSignalBlocker blocker(m_list);
    const bool keepValues = preferred >= 0 && preferred == currentIndex();
    const auto query = m_filter->text().simplified();
    const auto entries = m_library.entries();
    m_list->clear();
    int row = 0;
    for (int i = entries.size() - 1; i >= 0; --i) {
        const auto entry = entries.at(i).toObject();
        const auto heading = title(entry) + '\n' + entry["category"].toString();
        if (!query.isEmpty() && !(heading + '\n' + summary(entry)).contains(query, Qt::CaseInsensitive)) continue;
        auto *item = new QListWidgetItem(heading, m_list);
        item->setData(Qt::UserRole, i);
        if (i == preferred) row = m_list->count() - 1;
    }
    if (m_list->count()) m_list->setCurrentRow(row);
    if (!keepValues || currentIndex() != preferred) showVersion();
}

void NodeTemplateDialog::showVersion()
{
    const auto entry = current();
    const bool valid = !entry.isEmpty();
    m_title->setText(valid ? title(entry) : tr("No matching templates"));
    m_summary->setPlainText(valid ? summary(entry)
        : m_library.entries().isEmpty() ? tr("Select nodes on the canvas and save the selection, or import a template file.")
                                        : tr("Try another search or clear the filter."));
    populate(m_parameters, entry, false);
    m_parameters->setVisible(m_parameters->rowCount() > 0);
    m_export->setEnabled(valid);
    m_remove->setEnabled(valid);
    QString error;
    const bool compatible = valid && !NodeTemplates::prepare(m_context, entry, error).edits.isEmpty();
    m_copy->setEnabled(compatible);
    m_insert->setEnabled(compatible);
    if (!error.isEmpty()) m_summary->appendPlainText(error);
    else if (fontMetrics().horizontalAdvance(reconnectHint(entry)) > width() - 60)
        m_summary->appendPlainText(reconnectHint(entry));
    message(error.isEmpty() ? reconnectHint(entry) : error);
}

void NodeTemplateDialog::insert()
{
    if (!m_insert->isEnabled()) return;
    auto entry = current();
    QString error;
    if (collect(m_parameters, entry, false, error)) {
        m_plan = NodeTemplates::prepare(m_context, entry, error);
        if (!m_plan.edits.isEmpty()) {
            accept();
            return;
        }
    }
    message(error);
}

void NodeTemplateDialog::saveSelection()
{
    if (m_selection.isEmpty()) {
        message(m_captureError);
        return;
    }
    editCopy(m_selection, false);
}

void NodeTemplateDialog::editCopy(const QJsonObject &entry, bool newVersion)
{
    auto draft = entry;
    QString status;
    if (newVersion && !collect(m_parameters, draft, false, status)) {
        message(status);
        return;
    }
    QDialog editor(this);
    editor.setObjectName("templateMetadataDialog");
    editor.setWindowTitle(newVersion ? tr("Save as new version") : tr("Save selection as template"));
    editor.resize(650, 500);
    auto *root = new QVBoxLayout(&editor);
    auto *fields = new QFormLayout;
    auto *name = new QLineEdit(draft["name"].toString(), &editor);
    name->setMaxLength(96);
    name->setObjectName("templateName");
    auto *category = new QLineEdit(draft["category"].toString(), &editor);
    category->setObjectName("templateCategory");
    category->setMaxLength(60);
    auto *version = new QLineEdit(newVersion ? QString() : draft["version"].toString(), &editor);
    version->setMaxLength(32);
    version->setObjectName("templateVersionText");
    version->setPlaceholderText(tr("Current version: %1").arg(draft["version"].toString()));
    auto *description = new QPlainTextEdit(draft["description"].toString(), &editor);
    description->setObjectName("templateDescription");
    description->setFixedHeight(68);
    description->setTabChangesFocus(true);
    fields->addRow(tr("Name"), name);
    fields->addRow(tr("Category"), category);
    fields->addRow(tr("Version"), version);
    fields->addRow(tr("Description"), description);
    root->addLayout(fields);
    root->addWidget(label(&editor, tr("Checked values can be changed for each copy. All values are saved locally and included in exports. Remove any secrets first.")));
    auto *defaults = new QTableWidget(&editor);
    defaults->setObjectName("templateDefaults");
    populate(defaults, draft, true);
    root->addWidget(defaults, 1);
    auto *error = label(&editor);
    error->setObjectName("templateEditError");
    root->addWidget(error);
    auto *buttons = new QDialogButtonBox(&editor);
    auto *save = buttons->addButton(tr("Save template"), QDialogButtonBox::AcceptRole);
    save->setObjectName("templateCommit");
    save->setProperty("role", "primary");
    save->setAutoDefault(false);
    buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole)->setAutoDefault(false);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &editor, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &editor, [&] {
        draft["name"] = name->text().trimmed();
        draft["category"] = category->text().trimmed();
        draft["description"] = description->toPlainText();
        draft["version"] = version->text().trimmed();
        if (draft["name"].toString().isEmpty() || draft["category"].toString().isEmpty()
            || draft["version"].toString().isEmpty() || draft["description"].toString().size() > 1000) {
            error->setText(tr("Enter a name, category and version. Limit the description to 1,000 characters."));
            return;
        }
        if (!collect(defaults, draft, true, status)
            || NodeTemplates::prepare(m_context, draft, status).edits.isEmpty() || !m_library.add(draft, status)) {
            error->setText(status);
            return;
        }
        editor.accept();
    });
    QLineEdit *first = newVersion ? version : name;
    first->selectAll();
    first->setFocus();
    if (editor.exec() == QDialog::Accepted) {
        m_filter->clear();
        refresh(m_library.entries().size() - 1);
        message(tr("Saved in your local library. The blueprint is unchanged."));
    }
}

void NodeTemplateDialog::importFile()
{
    const auto path = QFileDialog::getOpenFileName(this, tr("Import template"), {}, tr("Node templates (*.bpt.json)"));
    if (path.isEmpty()) return;
    QString error;
    const auto entry = NodeTemplateLibrary::readTemplate(path, error);
    if (entry.isEmpty()) {
        message(error);
        return;
    }
    NodeTemplates::prepare(m_context, entry, error);
    QMessageBox question(QMessageBox::Question, tr("Import template"), {}, QMessageBox::NoButton, this);
    question.setTextFormat(Qt::PlainText);
    question.setText(tr("Add %1 to the local library?").arg(title(entry)));
    question.setInformativeText(error.isEmpty() ? tr("Review the details before inserting. Importing does not modify your project.") : error);
    question.setDetailedText(summary(entry, true) + '\n' + reconnectHint(entry));
    auto *add = question.addButton(tr("Import"), QMessageBox::AcceptRole);
    question.setDefaultButton(question.addButton(tr("Cancel"), QMessageBox::RejectRole));
    question.exec();
    if (question.clickedButton() != add) return;
    if (!m_library.add(entry, error)) {
        message(error);
        return;
    }
    m_filter->clear();
    refresh(m_library.entries().size() - 1);
}

void NodeTemplateDialog::exportFile()
{
    const auto entry = current();
    if (entry.isEmpty()) return;
    auto path = QFileDialog::getSaveFileName(this, tr("Export stored version with all defaults"), "template.bpt.json",
                                             tr("Node templates (*.bpt.json)"), nullptr, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) return;
    if (!path.endsWith(".bpt.json", Qt::CaseInsensitive)) path += ".bpt.json";
    QString error;
    message(NodeTemplateLibrary::exportTemplate(entry, path, error) ? tr("Exported %1").arg(path) : error);
}

void NodeTemplateDialog::removeVersion()
{
    const int index = currentIndex();
    if (index < 0) return;
    QMessageBox confirm(QMessageBox::Warning, tr("Remove template version"), {}, QMessageBox::NoButton, this);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setText(tr("Remove %1 from the local library? Existing copies will stay in their blueprints.").arg(title(current())));
    auto *remove = confirm.addButton(tr("Remove"), QMessageBox::DestructiveRole);
    confirm.setDefaultButton(confirm.addButton(tr("Cancel"), QMessageBox::RejectRole));
    confirm.exec();
    if (confirm.clickedButton() != remove) return;
    QString error;
    if (m_library.remove(index, error)) refresh();
    else message(error);
}
