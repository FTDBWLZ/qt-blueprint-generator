#include "app/blueprint_v2_edit_dialog.h"
#include "blueprint/qt_pipeline_nodes.h"
#include "app/blueprint_v2_history.h"
#include "app/plain_line_breaks.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QTextDocument>
#include <QVBoxLayout>
#include <limits>

namespace {
enum ScalarType { TextType, NumberType, BooleanType, NullType };

QString descriptionText(const QPlainTextEdit *editor)
{
    // toPlainText() also replaces non-breaking spaces and Unicode line separators.
    QString text = editor->document()->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

QLineEdit *makeInput(QWidget *parent, const QString &name, const QString &text)
{
    auto *input = new QLineEdit(parent);
    input->setObjectName(name);
    // A valid property may exceed QLineEdit's default 32,767 characters.
    input->setMaxLength(std::numeric_limits<int>::max());
    input->setText(text);
    return input;
}
}

QString BlueprintV2EditDialog::Field::value() const
{
    if (!type)
        return input->text(); // Project and port names are already plain strings.

    switch (type->currentIndex()) {
    case TextType: {
        const auto text = description ? descriptionText(description) : input->text();
        // Keep the original line endings if the user made no change or undid it.
        if (description && text == initialText && current.startsWith('"'))
            return current;
        // Use Qt's encoder for quotes, control characters and backslashes.
        const QByteArray encoded = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
        return QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
    }
    case NumberType:
        return input->text(); // Avoid rounding and preserve negative zero.
    case BooleanType:
        return boolean->isChecked() ? QStringLiteral("true") : QStringLiteral("false");
    default:
        return QStringLiteral("null");
    }
}

BlueprintV2EditDialog::BlueprintV2EditDialog(const QJsonObject &targets, int sourceIndex,
                                             const QJsonObject &baseline, const QJsonArray &pending,
                                             QWidget *parent)
    : QDialog(parent), m_baseline(baseline), m_pending(pending)
{
    setObjectName("v2EditValuesDialog");
    setWindowTitle(tr("Edit properties"));
    auto *layout = new QVBoxLayout(this);
    auto *note = new QLabel(tr("Apply updates the blueprint. Save the project to write changes to disk."), this);
    note->setWordWrap(true);
    layout->addWidget(note);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    m_formContents = new QWidget(scroll);
    auto *fields = new QVBoxLayout(m_formContents);
    auto *form = new QFormLayout;
    fields->addLayout(form);
    auto *advanced = new QCheckBox(tr("Advanced settings"), m_formContents);
    advanced->setObjectName("v2AdvancedFields");
    fields->addWidget(advanced);
    auto *extra = new QWidget(m_formContents);
    auto *extraForm = new QFormLayout(extra);
    extraForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    extraForm->setContentsMargins(0, 0, 0, 0);
    fields->addWidget(extra);
    fields->addStretch();
    extra->hide();
    connect(advanced, &QCheckBox::toggled, extra, &QWidget::setVisible);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    scroll->setWidget(m_formContents);
    layout->addWidget(scroll, 1);

    auto addName = [&](const QString &label, const QString &name, const QString &value, const QJsonObject &target) {
        auto *parent = sourceIndex < 0 ? m_formContents : extra;
        auto *input = makeInput(parent, name, value);
        auto *caption = new QLabel(label, parent);
        caption->setTextFormat(Qt::PlainText);
        caption->setBuddy(input);
        (sourceIndex < 0 ? form : extraForm)->addRow(caption, input);
        m_fields.append(Field{input, nullptr, nullptr, target, value});
    };
    addName(tr("Project name"), "v2ProjectNameEdit", targets["projectName"].toString(), {{"kind", "project-name"}});

    for (const auto &value : targets["nodes"].toArray()) {
        const auto node = value.toObject();
        int index = -1;
        if (!BlueprintV2History::validNonNegativeIndex(node.value("sourceIndex"), index) || index != sourceIndex)
            continue;

        int row = 0;
        for (const auto &p : node["properties"].toArray()) {
            const auto property = p.toObject();
            const QString key = property.value("property").toString();
            const QString literal = property.value("valueLiteral").toString();
            const auto parsed = QJsonDocument::fromJson("[" + literal.toUtf8() + "]").array();
            if (key.isEmpty() || parsed.size() != 1)
                continue;
            const auto scalar = parsed.at(0);
            if (scalar.isObject() || scalar.isArray())
                continue;

            // The reader only exposes the current literal. A selector also lets users
            // repair invalid values and switch types on nullable or union properties.
            const QString label = key == "name" ? tr("Node name")
                                  : key == "description" ? tr("Description") : tr("Property %1").arg(key);
            auto *editors = new QHBoxLayout;
            auto *type = new QComboBox(m_formContents);
            type->setObjectName(QString("v2PropertyType_%1").arg(row));
            type->setAccessibleName(tr("Type of %1").arg(label));
            type->addItems({tr("Text"), tr("Number"), tr("Boolean"), tr("Null")});
            type->setCurrentIndex(scalar.isString() ? TextType : scalar.isDouble() ? NumberType
                                                  : scalar.isBool() ? BooleanType : NullType);
            auto *input = makeInput(m_formContents, QString("v2Property_%1").arg(row),
                                    scalar.isDouble() ? literal : scalar.toString());
            input->setProperty("propertyName", key);
            input->setAccessibleName(label);
            static const QRegularExpression jsonNumber(
                QStringLiteral(R"(-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)"));
            auto *number = new QRegularExpressionValidator(jsonNumber, input);
            auto *boolean = new QCheckBox(m_formContents);
            boolean->setObjectName(QString("v2PropertyBool_%1").arg(row));
            boolean->setAccessibleName(label);
            auto showBoolean = [boolean](bool checked) { boolean->setText(checked ? tr("True") : tr("False")); };
            connect(boolean, &QCheckBox::toggled, this, showBoolean);
            boolean->setChecked(scalar.toBool());
            showBoolean(boolean->isChecked());

            const bool primary = key == "name" || key == "description";
            QPlainTextEdit *description = nullptr;
            if (key == "description") {
                description = new QPlainTextEdit(m_formContents);
                description->setObjectName("v2DescriptionEdit");
                description->setAccessibleName(label);
                description->setPlaceholderText(tr("Describe what this node should do."));
                description->setTabChangesFocus(true);
                new PlainLineBreaks(description);
                description->setPlainText(scalar.toString());
                description->setFixedHeight(description->fontMetrics().lineSpacing() * 5 + 16);
                editors->addWidget(description, 1);
            }
            if (primary && scalar.isString()) {
                type->hide();
                connect(advanced, &QCheckBox::toggled, type, &QWidget::setVisible);
            }
            editors->insertWidget(0, type);
            editors->addWidget(input, 1);
            editors->addWidget(boolean, 1);
            auto *caption = new QLabel(label, m_formContents);
            caption->setTextFormat(Qt::PlainText);
            (primary ? form : extraForm)->addRow(caption, editors);
            QLabel *hint = nullptr;
            if (description) {
                hint = new QLabel(description->placeholderText(), m_formContents);
                hint->setObjectName("v2DescriptionHint");
                hint->setWordWrap(true);
                form->addRow(hint);
            }
            auto changeType = [input, boolean, number, description, hint](int kind) {
                if (hint)
                    hint->setVisible(kind == TextType);
                if (description)
                    description->setVisible(kind == TextType);
                input->setVisible((!description && kind == TextType) || kind == NumberType);
                input->setValidator(kind == NumberType ? number : nullptr);
                boolean->setVisible(kind == BooleanType);
            };
            connect(type, &QComboBox::currentIndexChanged, this, changeType);
            changeType(type->currentIndex());

            const QJsonObject target{{"kind", "node-property"}, {"sourceIndex", index}, {"property", key}};
            m_fields.append(Field{input, type, boolean, target, literal, description,
                                  description ? descriptionText(description) : QString()});
            ++row;
        }

        for (const auto &p : node["ports"].toArray()) {
            const auto port = p.toObject();
            int portIndex = -1;
            const QString id = port.value("portId").toString();
            if (!BlueprintV2History::validNonNegativeIndex(port.value("portIndex"), portIndex)
                || id.isEmpty() || !port.value("value").isString())
                continue;
            addName(tr("Port %1 display name").arg(id), QString("v2Port_%1").arg(portIndex), port["value"].toString(),
                    {{"kind", "port-name"}, {"sourceIndex", index}, {"portIndex", portIndex}, {"portId", id}});
        }
    }

    // A custom node may declare only scalar fields outside name/description.
    if (form->rowCount() == 0)
        advanced->setChecked(true);
    advanced->setVisible(extraForm->rowCount() > 0 && m_fields.size() > 1);

    m_error = new QLabel(this);
    m_error->setObjectName("v2EditError");
    m_error->setTextFormat(Qt::PlainText);
    m_error->setWordWrap(true);
    m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_error);
    auto *buttons = new QDialogButtonBox(this);
    m_apply = buttons->addButton(tr("Apply preview (not saved)"), QDialogButtonBox::ActionRole);
    m_apply->setObjectName("v2ApplyPreviewButton");
    buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    layout->addWidget(buttons);
    connect(m_apply, &QPushButton::clicked, this, [this, advanced] {
        for (const auto &field : m_fields) {
            if (!field.input->hasAcceptableInput()) {
                advanced->setChecked(true);
                m_error->setText(tr("Enter a number for %1.").arg(field.input->accessibleName()));
                field.input->setFocus();
                return;
            }
        }
        emit previewRequested();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &BlueprintV2EditDialog::reject);
    resize(640, 440);
}

QJsonArray BlueprintV2EditDialog::deltaEdits() const
{
    QJsonArray delta;
    for (const auto &field : m_fields) {
        const auto value = field.value();
        if (field.type ? BlueprintV2History::sameJsonScalarLiteral(value, field.current) : value == field.current)
            continue;
        auto edit = field.target;
        edit[field.type ? "valueLiteral" : "value"] = value;
        delta.append(edit);
    }
    return delta;
}

QJsonArray BlueprintV2EditDialog::edits() const
{
    return BlueprintV2History::appendEdits(m_pending, deltaEdits(), m_baseline);
}

void BlueprintV2EditDialog::setPending(bool pending)
{
    m_busy = pending;
    m_apply->setEnabled(!pending);
    m_formContents->setEnabled(!pending);
    m_error->setText(pending ? tr("Validating preview…") : QString());
}

void BlueprintV2EditDialog::showError(const QString &error)
{
    setPending(false);
    m_error->setText(error);
}

void BlueprintV2EditDialog::reject()
{
    if (!m_busy)
        QDialog::reject();
}

void BlueprintV2EditDialog::setNodeType(const QString &typeId)
{
    auto *editor = findChild<QPlainTextEdit *>("v2DescriptionEdit");
    if (!editor) return;
    if (QtPipeline::logic(typeId))
        editor->setPlaceholderText(tr("Describe the inputs, processing and result. For example, parse temperature and humidity from serial data and warn when either exceeds its limit."));
    else if (QtPipeline::page(typeId))
        editor->setPlaceholderText(tr("Describe the page and its interactions. For example, center the greeting and show the count below it."));
    if (auto *hint = findChild<QLabel *>("v2DescriptionHint"))
        hint->setText(editor->placeholderText());
    editor->setPlaceholderText(tr("Describe what this node should do."));
}
