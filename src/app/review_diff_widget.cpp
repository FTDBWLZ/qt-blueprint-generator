#include "app/review_diff_widget.h"
#include "app/plain_line_breaks.h"
#include "ui/theme.h"

#include <QAbstractItemView>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QHeaderView>
#include <QInputMethodEvent>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextOption>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>
#include <utility>

namespace {
constexpr int kColLeftLine = 0;
constexpr int kColLeftCode = 1;
constexpr int kColRightLine = 2;
constexpr int kColRightCode = 3;
constexpr int kColumnCount = 4;
} // namespace

// Pan only the source text. The comparison divider and both line/comment
// gutters stay in view, even when one side has a very long line.
class ReviewDiffWidget::CodeDelegate final : public QStyledItemDelegate
{
public:
    explicit CodeDelegate(QScrollBar *scrollBar, QObject *parent)
        : QStyledItemDelegate(parent), m_scrollBar(scrollBar) {}

    void setContentWidth(int width) { m_contentWidth = width; }
    int maximumOffset(int width) const
    {
        return std::max(0, m_contentWidth - std::max(0, width - EditorTheme::SpaceLarge));
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const int offset = std::min(m_scrollBar->value(), maximumOffset(option.rect.width()));
        if (!offset) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        auto shifted = option;
        shifted.rect.adjust(-offset, 0, 0, 0);
        painter->save();
        painter->setClipRect(option.rect, Qt::IntersectClip);
        QStyledItemDelegate::paint(painter, shifted, index);
        painter->restore();
    }

private:
    QScrollBar *m_scrollBar;
    int m_contentWidth = 0;
};

// ============================================================================
// ReviewCodeEdit
// ============================================================================

class ReviewCodeEdit::LineNumberArea final : public QWidget
{
public:
    explicit LineNumberArea(ReviewCodeEdit *editor)
        : QWidget(editor)
        , m_editor(editor)
    {
        setObjectName(QStringLiteral("reviewCodeLineNumbers"));
        setFocusPolicy(Qt::NoFocus);
    }

    QSize sizeHint() const override
    {
        return QSize(m_editor->lineNumberAreaWidth(), 0);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        m_editor->paintLineNumberArea(event);
    }

private:
    ReviewCodeEdit *m_editor;
};

ReviewCodeEdit::ReviewCodeEdit(QWidget *parent)
    : QPlainTextEdit(parent)
    , m_lineNumberArea(new LineNumberArea(this))
{
    setFont(EditorTheme::codeFont());
    new PlainLineBreaks(this);

    connect(this, &QPlainTextEdit::blockCountChanged,
            this, &ReviewCodeEdit::updateLineNumberAreaWidth);
    connect(this, &QPlainTextEdit::updateRequest,
            this, &ReviewCodeEdit::updateLineNumberArea);
    connect(document(), &QTextDocument::contentsChange, this, &ReviewCodeEdit::trackEdit);
    connect(document(), &QTextDocument::undoCommandAdded, this, [this] { m_redo.clear(); });

    updateLineNumberAreaWidth(0);
}

void ReviewCodeEdit::setSourceText(const QString &text)
{
    m_literals.clear();
    m_pending.clear();
    m_removed.clear();
    m_redo.clear();
    setPlainText(text);
    m_undoSteps = document()->availableUndoSteps();
    m_literals = literalPositions(text, 0);
    m_lineNumberArea->update();
}

QString ReviewCodeEdit::sourceText() const
{
    QString text = document()->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    for (const auto &[pos, character] : m_literals)
        if (pos >= 0 && pos < text.size() && text.at(pos) == '\n') text[pos] = character;
    return text;
}

void ReviewCodeEdit::keyPressEvent(QKeyEvent *event)
{
    // Qt's default Enter can reformat an empty paragraph as a separate
    // replacement of its boundary. Keep each newline a single text edit.
    if (!isReadOnly() && event->matches(QKeySequence::InsertParagraphSeparator)
        && textCursor().block().length() == 1) {
        insertPlainText(QStringLiteral("\n"));
        ensureCursorVisible();
        event->accept();
        return;
    }
    QPlainTextEdit::keyPressEvent(event);
}

QMimeData *ReviewCodeEdit::createMimeDataFromSelection() const
{
    auto *data = new QMimeData;
    const auto cursor = textCursor();
    if (cursor.hasSelection()) {
        // sourceText restores literal characters in document coordinates,
        // with a single LF at each original CRLF.
        const int start = cursor.selectionStart();
        data->setText(sourceText().mid(start, cursor.selectionEnd() - start));
    }
    return data;
}

void ReviewCodeEdit::insertFromMimeData(const QMimeData *data)
{
    const auto text = data->text();
    // A drop may finish its edit block after this call returns. Let trackEdit
    // consume the positions when the document reports the completed insert.
    m_pending = literalPositions(text, textCursor().selectionStart());
    // A document fragment can also mark the adjacent paragraph as
    // replaced. Plain text keeps both the edit and its undo range exact.
    if (!text.isEmpty() && (!m_pending.isEmpty() || !m_literals.isEmpty()))
        insertPlainText(text);
    else
        QPlainTextEdit::insertFromMimeData(data);
}

void ReviewCodeEdit::inputMethodEvent(QInputMethodEvent *event)
{
    const auto cursor = textCursor();
    const int start = cursor.selectionStart() + event->replacementStart();
    const int removed = cursor.selectionEnd() - cursor.selectionStart() + event->replacementLength();
    QScopedValueRollback replacing(m_inputRange, qMakePair(start, removed));
    QScopedValueRollback pending(m_pending, literalPositions(event->commitString(), start));
    QPlainTextEdit::inputMethodEvent(event);
}

QVector<ReviewCodeEdit::Literal> ReviewCodeEdit::literalPositions(const QString &text, int start)
{
    QVector<Literal> positions;
    int position = start;
    for (qsizetype i = 0; i < text.size(); ++i, ++position) {
        const QChar c = text.at(i);
        if (isLiteralBoundary(c)) positions.append({position, c});
        else if (c == '\r' && i + 1 < text.size() && text.at(i + 1) == '\n') ++i;
    }
    return positions;
}

qsizetype ReviewCodeEdit::literalIndex(int position) const
{
    const auto it = std::lower_bound(m_literals.cbegin(), m_literals.cend(), position,
        [](const Literal &literal, int pos) { return literal.position < pos; });
    return it - m_literals.cbegin();
}

void ReviewCodeEdit::trackEdit(int start, int removed, int added)
{
    const int previousSteps = std::exchange(m_undoSteps, document()->availableUndoSteps());
    if (m_literals.isEmpty() && m_removed.isEmpty() && m_redo.isEmpty() && m_pending.isEmpty()) return;
    // Preedit and commit can notify the entire block. Use the input
    // method's replacement range and the document's actual length delta.
    if (m_inputRange.first >= 0) {
        start = m_inputRange.first;
        added += m_inputRange.second - removed;
        removed = m_inputRange.second;
    }
    // Keep only the affected literals in the undo history. Editing after the
    // last one requires no copying or sorting of the existing positions.
    const auto first = literalIndex(start);
    const auto count = removed ? literalIndex(start + removed) - first : 0;
    if (count) {
        if (m_undoSteps > previousSteps) m_removed[m_undoSteps].append(m_literals.sliced(first, count));
        else if (m_undoSteps < previousSteps) m_redo[previousSteps].append(m_literals.sliced(first, count));
        m_literals.remove(first, count);
    }
    if (added != removed) {
        for (auto i = first; i < m_literals.size(); ++i) m_literals[i].position += added - removed;
    }
    QVector<Literal> inserted;
    if (m_undoSteps < previousSteps) inserted = m_removed.take(previousSteps);
    else if (m_undoSteps > previousSteps) inserted = m_redo.take(m_undoSteps);
    if (added && !m_pending.isEmpty()) inserted = std::exchange(m_pending, {});
    if (!inserted.isEmpty()) {
        m_literals.insert(first, inserted.size(), Literal{});
        std::copy(inserted.cbegin(), inserted.cend(), m_literals.begin() + first);
    }
    if (count || !inserted.isEmpty()) m_lineNumberArea->update();
}

void ReviewCodeEdit::setFirstLineNumber(int line)
{
    m_firstLine = std::max(1, line);
    updateLineNumberAreaWidth();
    m_lineNumberArea->update();
}

int ReviewCodeEdit::lineNumberForBlock(const QTextBlock &block) const
{
    if (!block.isValid()) return 0;
    const auto index = literalIndex(block.position());
    if (index && m_literals.at(index - 1).position == block.position() - 1) return 0;
    return block.blockNumber() + m_firstLine - static_cast<int>(index);
}

int ReviewCodeEdit::lineNumberAreaWidth() const
{
    int digits = 1;
    int maxBlock = std::max(1, blockCount()) + m_firstLine - 1;
    while (maxBlock >= 10) {
        maxBlock /= 10;
        ++digits;
    }
    digits = std::max(digits, 2);
    const QFontMetrics fm(font());
    return fm.horizontalAdvance(QLatin1Char('9')) * digits + EditorTheme::SpaceMedium * 2;
}

void ReviewCodeEdit::updateLineNumberAreaWidth(int /*newBlockCount*/)
{
    setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
    updateLineNumberAreaGeometry();
}

void ReviewCodeEdit::updateLineNumberAreaGeometry()
{
    const QRect cr = contentsRect();
    m_lineNumberArea->setGeometry(QRect(cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()));
}

void ReviewCodeEdit::updateLineNumberArea(const QRect &rect, int dy)
{
    if (dy != 0) {
        m_lineNumberArea->scroll(0, dy);
    } else {
        m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());
    }
    if (rect.contains(viewport()->rect())) {
        updateLineNumberAreaWidth(0);
    }
}

void ReviewCodeEdit::resizeEvent(QResizeEvent *event)
{
    QPlainTextEdit::resizeEvent(event);
    updateLineNumberAreaGeometry();
}

void ReviewCodeEdit::changeEvent(QEvent *event)
{
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::PaletteChange
        || event->type() == QEvent::StyleChange
        || event->type() == QEvent::FontChange) {
        updateLineNumberAreaWidth(0);
        m_lineNumberArea->update();
    }
}

void ReviewCodeEdit::paintLineNumberArea(QPaintEvent *event)
{
    const auto &c = EditorTheme::colors();
    QPainter painter(m_lineNumberArea);
    painter.fillRect(event->rect(), c.window);

    // Subtle divider between gutter and code viewport.
    painter.setPen(c.border);
    const int rightEdge = m_lineNumberArea->width() - 1;
    painter.drawLine(rightEdge, event->rect().top(), rightEdge, event->rect().bottom());

    painter.setFont(font());
    painter.setPen(c.textMuted);

    QTextBlock block = firstVisibleBlock();
    qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
    qreal bottom = top + blockBoundingRect(block).height();
    const int textHeight = fontMetrics().height();
    const int textWidth = std::max(0, m_lineNumberArea->width() - EditorTheme::SpaceMedium);

    while (block.isValid() && top <= event->rect().bottom()) {
        const int line = lineNumberForBlock(block);
        if (line && block.isVisible() && bottom >= event->rect().top()) {
            const QString number = QString::number(line);
            painter.drawText(0, qRound(top), textWidth, textHeight,
                             Qt::AlignRight | Qt::AlignVCenter, number);
        }
        block = block.next();
        top = bottom;
        bottom = top + blockBoundingRect(block).height();
    }
}

// ============================================================================
// ReviewDiffWidget
// ============================================================================

ReviewDiffWidget::ReviewDiffWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(EditorTheme::SpaceSmall);

    m_noticeLabel = new QLabel(this);
    m_noticeLabel->setObjectName(QStringLiteral("reviewDiffNotice"));
    m_noticeLabel->setTextFormat(Qt::PlainText);
    m_noticeLabel->setWordWrap(true);
    m_noticeLabel->setVisible(false);
    layout->addWidget(m_noticeLabel);

    m_table = new QTableWidget(0, kColumnCount, this);
    m_table->setObjectName(QStringLiteral("reviewDiffTable"));
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideNone);
    m_table->setShowGrid(false);
    m_table->setSortingEnabled(false);
    m_table->setCornerButtonEnabled(false);
    m_table->setAlternatingRowColors(false);
    m_table->setFont(EditorTheme::codeFont());

    auto *vHeader = m_table->verticalHeader();
    vHeader->setVisible(false);
    vHeader->setSectionResizeMode(QHeaderView::Fixed);

    auto *hHeader = m_table->horizontalHeader();
    hHeader->setStretchLastSection(false);
    hHeader->setHighlightSections(false);
    hHeader->setSectionsClickable(false);
    hHeader->setSectionResizeMode(kColLeftLine, QHeaderView::Fixed);
    hHeader->setSectionResizeMode(kColLeftCode, QHeaderView::Stretch);
    hHeader->setSectionResizeMode(kColRightLine, QHeaderView::Fixed);
    hHeader->setSectionResizeMode(kColRightCode, QHeaderView::Stretch);

    layout->addWidget(m_table, 1);

    m_codeScrollBar = new QScrollBar(Qt::Horizontal, this);
    m_codeScrollBar->setObjectName(QStringLiteral("reviewDiffCodeScrollBar"));
    m_codeScrollBar->setFocusPolicy(Qt::TabFocus);
    m_codeScrollBar->hide();
    layout->addWidget(m_codeScrollBar);
    m_leftCode = new CodeDelegate(m_codeScrollBar, m_table);
    m_rightCode = new CodeDelegate(m_codeScrollBar, m_table);
    m_table->setItemDelegateForColumn(kColLeftCode, m_leftCode);
    m_table->setItemDelegateForColumn(kColRightCode, m_rightCode);
    connect(m_codeScrollBar, &QScrollBar::valueChanged, m_table->viewport(),
            qOverload<>(&QWidget::update));
    // Read both stretched widths after the header has finished laying out the sections.
    connect(hHeader, &QHeaderView::sectionResized, this, &ReviewDiffWidget::updateCodeScrollRange,
            Qt::QueuedConnection);

    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this](const QItemSelection &, const QItemSelection &) {
                handleSelectionChanged();
            });

    retranslate();
    refreshTheme();
    updateGutterWidths();
}

void ReviewDiffWidget::setHeaders(const QString &leftTitle, const QString &rightTitle)
{
    m_customHeaders = true;
    m_leftTitle = leftTitle;
    m_rightTitle = rightTitle;
    applyHeaders();
}

void ReviewDiffWidget::setDiff(const QString &leftText, const QString &rightText)
{
    m_diff = computeReviewDiff(leftText, rightText);

    m_candidateLineCount = 0;
    for (int i = m_diff.rows.size() - 1; i >= 0; --i) {
        if (m_diff.rows[i].rightLine.has_value()) {
            m_candidateLineCount = *m_diff.rows[i].rightLine;
            break;
        }
    }

    m_candidateLineToRow.fill(-1, m_candidateLineCount + 1);
    m_highlightedRange = {0, 0};

    const QFont codeFont = EditorTheme::codeFont();
    {
        const QSignalBlocker selectionBlocker(m_table->selectionModel());
        m_table->setUpdatesEnabled(false);
        m_table->clearSelection();
        m_codeScrollBar->setValue(0);
        const bool candidateOnly = leftText.isEmpty() && m_candidateLineCount > 0;
        m_table->setColumnHidden(kColLeftLine, candidateOnly);
        m_table->setColumnHidden(kColLeftCode, candidateOnly);
        m_table->setRowCount(static_cast<int>(m_diff.rows.size()));

        for (int r = 0; r < m_diff.rows.size(); ++r) {
            const ReviewDiffRow &row = m_diff.rows[r];
            if (row.rightLine.has_value()
                && *row.rightLine >= 1
                && *row.rightLine <= m_candidateLineCount) {
                m_candidateLineToRow[*row.rightLine] = r;
            }

            auto *leftNumItem = new QTableWidgetItem(
                row.leftLine.has_value() ? QString::number(*row.leftLine) : QString());
            leftNumItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            leftNumItem->setFont(codeFont);

            auto *leftCodeItem = new QTableWidgetItem(row.leftText);
            leftCodeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            leftCodeItem->setFont(codeFont);

            const int commentCount = row.rightLine.has_value()
                ? m_lineCommentCounts.value(*row.rightLine, 0)
                : 0;
            auto *rightNumItem = new QTableWidgetItem(
                row.rightLine.has_value() ? formatRightLineText(*row.rightLine, commentCount)
                                          : QString());
            rightNumItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            rightNumItem->setFont(codeFont);

            auto *rightCodeItem = new QTableWidgetItem(row.rightText);
            rightCodeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            rightCodeItem->setFont(codeFont);

            m_table->setItem(r, kColLeftLine, leftNumItem);
            m_table->setItem(r, kColLeftCode, leftCodeItem);
            m_table->setItem(r, kColRightLine, rightNumItem);
            m_table->setItem(r, kColRightCode, rightCodeItem);
        }
        m_table->setUpdatesEnabled(true);
    }

    m_noticeLabel->setVisible(m_diff.boundedFallback);
    applyRowStyles();
    updateGutterWidths();
    measureCodeWidths();

    const std::pair<int, int> emptySelection{0, 0};
    if (m_lastEmittedSelection != emptySelection) {
        m_lastEmittedSelection = emptySelection;
        emit selectedCandidateLinesChanged(0, 0);
    }
}

const ReviewDiffResult &ReviewDiffWidget::diffResult() const
{
    return m_diff;
}

void ReviewDiffWidget::setLineCommentCounts(const QMap<int, int> &counts)
{
    m_lineCommentCounts.clear();
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.key() > 0 && it.value() > 0) {
            m_lineCommentCounts.insert(it.key(), it.value());
        }
    }

    for (int r = 0; r < m_diff.rows.size(); ++r) {
        const ReviewDiffRow &row = m_diff.rows[r];
        if (auto *rightNumItem = m_table->item(r, kColRightLine)) {
            if (row.rightLine.has_value()) {
                const int count = m_lineCommentCounts.value(*row.rightLine, 0);
                rightNumItem->setText(formatRightLineText(*row.rightLine, count));
            } else {
                rightNumItem->setText(QString());
            }
        }
    }

    applyRowStyles();
    updateGutterWidths();
}

void ReviewDiffWidget::setHighlightedCandidateRange(int firstLine, int lastLine)
{
    if (firstLine <= 0 || lastLine <= 0 || m_candidateLineCount <= 0) {
        m_highlightedRange = {0, 0};
        applyRowStyles();
        return;
    }
    if (firstLine > lastLine) {
        std::swap(firstLine, lastLine);
    }
    firstLine = std::clamp(firstLine, 1, m_candidateLineCount);
    lastLine = std::clamp(lastLine, 1, m_candidateLineCount);

    m_highlightedRange = {firstLine, lastLine};
    m_codeScrollBar->setValue(0);
    applyRowStyles();
    selectCandidateLines(firstLine, lastLine);
}

void ReviewDiffWidget::selectCandidateLines(int firstLine, int lastLine)
{
    if (firstLine <= 0 || lastLine <= 0 || m_candidateLineCount <= 0) {
        m_table->clearSelection();
        return;
    }
    if (firstLine > lastLine) {
        std::swap(firstLine, lastLine);
    }
    firstLine = std::clamp(firstLine, 1, m_candidateLineCount);
    lastLine = std::clamp(lastLine, 1, m_candidateLineCount);

    const int firstRow = m_candidateLineToRow[firstLine];
    const int lastRow = m_candidateLineToRow[lastLine];
    if (firstRow < 0 || lastRow < 0) {
        return;
    }

    auto *model = m_table->model();
    const QModelIndex topLeft = model->index(firstRow, kColLeftLine);
    const QModelIndex bottomRight = model->index(lastRow, kColRightCode);
    m_table->selectionModel()->select(
        QItemSelection(topLeft, bottomRight),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_table->selectionModel()->setCurrentIndex(
        model->index(firstRow, kColRightCode), QItemSelectionModel::NoUpdate);
    m_table->scrollTo(model->index(firstRow, kColRightCode), QAbstractItemView::PositionAtCenter);
}

std::pair<int, int> ReviewDiffWidget::selectedCandidateLines() const
{
    const QModelIndexList selectedRows = m_table->selectionModel()->selectedRows();
    int minLine = std::numeric_limits<int>::max();
    int maxLine = 0;

    for (const QModelIndex &idx : selectedRows) {
        const int r = idx.row();
        if (r < 0 || r >= m_diff.rows.size()) {
            continue;
        }
        if (m_diff.rows[r].rightLine.has_value()) {
            const int line = *m_diff.rows[r].rightLine;
            minLine = std::min(minLine, line);
            maxLine = std::max(maxLine, line);
        }
    }

    if (maxLine == 0) {
        return {0, 0};
    }
    return {minLine, maxLine};
}

int ReviewDiffWidget::candidateLineCount() const
{
    return m_candidateLineCount;
}

int ReviewDiffWidget::rowCount() const
{
    return static_cast<int>(m_diff.rows.size());
}

void ReviewDiffWidget::refreshTheme()
{
    if (m_refreshingTheme) {
        return;
    }
    m_refreshingTheme = true;

    const auto &c = EditorTheme::colors();
    const QFont codeFont = EditorTheme::codeFont();
    if (m_table->font() != codeFont) {
        m_table->setFont(codeFont);
        measureCodeWidths();
    }

    const int rowHeight = QFontMetrics(codeFont).height() + EditorTheme::SpaceSmall;
    m_table->verticalHeader()->setMinimumSectionSize(rowHeight);
    m_table->verticalHeader()->setDefaultSectionSize(rowHeight);

    m_noticeLabel->setStyleSheet(QStringLiteral(
        "background: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 4px 8px;")
            .arg(c.nodeHeader.name(), c.nodeHeaderText.name(), c.border.name()));

    applyRowStyles();
    updateGutterWidths();

    m_refreshingTheme = false;
}

void ReviewDiffWidget::retranslate()
{
    m_noticeLabel->setText(
        tr("Large diff aligned with bounded fallback; line numbers remain exact."));
    applyHeaders();
    applyRowStyles();
}

void ReviewDiffWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        refreshTheme();
    } else if (event->type() == QEvent::LanguageChange) {
        retranslate();
    }
}

void ReviewDiffWidget::applyHeaders()
{
    const QString leftTitle = m_customHeaders ? m_leftTitle : tr("Current file");
    const QString rightTitle = m_customHeaders ? m_rightTitle : tr("Candidate");
    m_table->setHorizontalHeaderLabels({QString(), leftTitle, QString(), rightTitle});
}

void ReviewDiffWidget::applyRowStyles()
{
    const auto &c = EditorTheme::colors();
    const QFont codeFont = EditorTheme::codeFont();
    QFont boldCodeFont = codeFont;
    boldCodeFont.setBold(true);

    for (int r = 0; r < m_diff.rows.size(); ++r) {
        const ReviewDiffRow &row = m_diff.rows[r];
        auto *leftNum = m_table->item(r, kColLeftLine);
        auto *leftCode = m_table->item(r, kColLeftCode);
        auto *rightNum = m_table->item(r, kColRightLine);
        auto *rightCode = m_table->item(r, kColRightCode);
        if (!leftNum || !leftCode || !rightNum || !rightCode) {
            continue;
        }

        // Left side styling
        QColor leftNumBg = c.window;
        QColor leftNumFg = c.textMuted;
        QColor leftCodeBg = c.surface;
        QColor leftCodeFg = c.text;

        if (!row.leftLine.has_value()) {
            leftNumBg = c.surfaceAlt;
            leftNumFg = c.textMuted;
            leftCodeBg = c.surfaceAlt;
            leftCodeFg = c.textMuted;
        } else if (row.kind == ReviewDiffRowKind::Removed || row.kind == ReviewDiffRowKind::Modified) {
            leftNumBg = c.diffRemoved;
            leftNumFg = c.text;
            leftCodeBg = c.diffRemoved;
            leftCodeFg = c.text;
        }

        leftNum->setBackground(leftNumBg);
        leftNum->setForeground(leftNumFg);
        leftNum->setFont(codeFont);
        leftCode->setBackground(leftCodeBg);
        leftCode->setForeground(leftCodeFg);
        leftCode->setFont(codeFont);

        // Right side styling
        QColor rightNumBg = c.window;
        QColor rightNumFg = c.textMuted;
        QColor rightCodeBg = c.surface;
        QColor rightCodeFg = c.text;
        QFont rightNumFont = codeFont;
        QString commentTooltip;

        if (!row.rightLine.has_value()) {
            rightNumBg = c.surfaceAlt;
            rightNumFg = c.textMuted;
            rightCodeBg = c.surfaceAlt;
            rightCodeFg = c.textMuted;
        } else {
            const int line = *row.rightLine;
            const int commentCount = m_lineCommentCounts.value(line, 0);
            const bool isDiffRight = (row.kind == ReviewDiffRowKind::Added
                                      || row.kind == ReviewDiffRowKind::Modified);
            const bool isHighlighted = (m_highlightedRange.first > 0
                                        && line >= m_highlightedRange.first
                                        && line <= m_highlightedRange.second);

            if (isDiffRight) {
                rightNumBg = c.diffAdded;
                rightNumFg = c.text;
                rightCodeBg = c.diffAdded;
                rightCodeFg = c.text;
            }

            if (commentCount > 0) {
                rightNumFont = boldCodeFont;
                rightNumBg = c.nodeHeader;
                rightNumFg = c.nodeHeaderText;
                if (!isDiffRight) {
                    rightCodeBg = c.nodeSelectedBody;
                }
                commentTooltip = tr("%n review comment(s)", "", commentCount);
            }

            if (isHighlighted) {
                rightNumFont = boldCodeFont;
                rightNumBg = c.accent;
                rightNumFg = c.onAccent;
                if (!isDiffRight) {
                    rightCodeBg = c.nodeHeader;
                }
            }
        }

        rightNum->setBackground(rightNumBg);
        rightNum->setForeground(rightNumFg);
        rightNum->setFont(rightNumFont);
        rightNum->setToolTip(commentTooltip);

        rightCode->setBackground(rightCodeBg);
        rightCode->setForeground(rightCodeFg);
        rightCode->setFont(codeFont);
        rightCode->setToolTip(commentTooltip);
    }
}

void ReviewDiffWidget::updateGutterWidths()
{
    const QFont codeFont = EditorTheme::codeFont();
    QFont boldCodeFont = codeFont;
    boldCodeFont.setBold(true);
    const QFontMetrics fm(codeFont);
    const QFontMetrics boldFm(boldCodeFont);

    const int padding = EditorTheme::SpaceLarge + EditorTheme::SpaceSmall;
    int leftWidth = fm.horizontalAdvance(QStringLiteral("999")) + padding;
    int rightWidth = fm.horizontalAdvance(QStringLiteral("999")) + padding;

    int maxLeftLine = 0;
    for (int i = m_diff.rows.size() - 1; i >= 0; --i) {
        if (m_diff.rows[i].leftLine.has_value()) {
            maxLeftLine = *m_diff.rows[i].leftLine;
            break;
        }
    }
    if (maxLeftLine > 0) {
        leftWidth = std::max(leftWidth, fm.horizontalAdvance(QString::number(maxLeftLine)) + padding);
    }

    if (m_candidateLineCount > 0) {
        rightWidth = std::max(
            rightWidth, fm.horizontalAdvance(QString::number(m_candidateLineCount)) + padding);
    }

    for (auto it = m_lineCommentCounts.cbegin(); it != m_lineCommentCounts.cend(); ++it) {
        if (it.key() >= 1 && it.key() <= m_candidateLineCount && it.value() > 0) {
            const QString badge = formatRightLineText(it.key(), it.value());
            rightWidth = std::max(rightWidth, boldFm.horizontalAdvance(badge) + padding);
        }
    }

    m_table->setColumnWidth(kColLeftLine, leftWidth);
    m_table->setColumnWidth(kColRightLine, rightWidth);
}

void ReviewDiffWidget::measureCodeWidths()
{
    // Measure once per diff/font. Selection, comments, scroll and resize only
    // need the cached width, regardless of the number of rows in the file.
    const QFontMetrics metrics = m_table->fontMetrics();
    const QTextOption option;
    int left = 0;
    int right = 0;
    for (const auto &row : m_diff.rows) {
        const int leftWidth = row.leftLine ? metrics.horizontalAdvance(row.leftText, option) : 0;
        left = std::max(left, leftWidth);
        if (row.rightLine) {
            const int rightWidth = row.rightText == row.leftText
                ? leftWidth : metrics.horizontalAdvance(row.rightText, option);
            right = std::max(right, rightWidth);
        }
    }
    m_leftCode->setContentWidth(left);
    m_rightCode->setContentWidth(right);
    m_codeScrollBar->setSingleStep(metrics.horizontalAdvance(QLatin1Char('M')));
    updateCodeScrollRange();
}

void ReviewDiffWidget::updateCodeScrollRange()
{
    const int width = m_table->columnWidth(kColRightCode);
    const int leftLimit = m_table->isColumnHidden(kColLeftCode)
        ? 0 : m_leftCode->maximumOffset(m_table->columnWidth(kColLeftCode));
    m_codeScrollBar->setPageStep(std::max(0, width - EditorTheme::SpaceLarge));
    m_codeScrollBar->setRange(0, std::max(leftLimit, m_rightCode->maximumOffset(width)));
    m_codeScrollBar->setVisible(m_codeScrollBar->maximum() > 0);
}

void ReviewDiffWidget::handleSelectionChanged()
{
    const auto range = selectedCandidateLines();
    if (range != m_lastEmittedSelection) {
        m_lastEmittedSelection = range;
        emit selectedCandidateLinesChanged(range.first, range.second);
    }
}

QString ReviewDiffWidget::formatRightLineText(int line, int commentCount) const
{
    if (commentCount > 0) {
        return QStringLiteral("%1 [%2]").arg(line).arg(commentCount);
    }
    return QString::number(line);
}
