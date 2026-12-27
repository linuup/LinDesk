#include "desktop/FilenameEditor.h"

#include <QAbstractTextDocumentLayout>
#include <QFileInfo>
#include <QMimeData>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QtMath>
#include <windows.h>

namespace {

bool isIllegalWindowsFilenameChar(QChar ch)
{
    const ushort code = ch.unicode();
    if (code < 32) {
        return true;
    }
    switch (code) {
    case '\\':
    case '/':
    case ':':
    case '*':
    case '?':
    case '"':
    case '<':
    case '>':
    case '|':
        return true;
    default:
        return false;
    }
}

QString sanitizeFilenameChars(const QString& input, bool* hadInvalidOut = nullptr)
{
    QString filtered;
    filtered.reserve(input.size());
    bool hadInvalid = false;

    for (const QChar ch : input) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            continue;
        }
        if (isIllegalWindowsFilenameChar(ch)) {
            hadInvalid = true;
            continue;
        }
        filtered.append(ch);
    }

    if (hadInvalidOut) {
        *hadInvalidOut = hadInvalid;
    }
    return filtered;
}

} // namespace

FilenameEditor::FilenameEditor(QWidget* parent)
    : QTextEdit(parent)
{
    setAcceptRichText(false);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    setLineWrapMode(QTextEdit::WidgetWidth);

    document()->setDocumentMargin(0);
    QTextOption textOption = document()->defaultTextOption();
    textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    textOption.setAlignment(Qt::AlignHCenter);
    document()->setDefaultTextOption(textOption);

    setStyleSheet(
        "QTextEdit {"
        "  background: white;"
        "  color: black;"
        "  border: 1px solid #0078d7;"
        "  padding: 0px;"
        "  margin: 0px;"
        "  selection-background-color: #0078d7;"
        "  selection-color: white;"
        "}"
    );

    connect(this, &QTextEdit::textChanged, this, [this]() {
        const QString raw = toPlainText();
        bool hadInvalid = false;
        QString current = sanitizeFilenameChars(raw, &hadInvalid);

        bool wasTruncated = false;
        if (current.size() > m_maxLength) {
            current = current.left(m_maxLength);
            wasTruncated = true;
        }

        if (current != raw) {
            const int oldPos = textCursor().position();
            {
                QSignalBlocker blocker(this);
                setPlainText(current);
                applyCenteredFormat();
                QTextCursor cursor = textCursor();
                cursor.setPosition(qMin(oldPos, current.size()));
                setTextCursor(cursor);
            }

            if (!m_suppressRejectFeedback && (hadInvalid || wasTruncated)) {
                MessageBeep(MB_OK);
                emit inputRejected(
                    wasTruncated ? InputRejectReason::MaxLengthExceeded : InputRejectReason::InvalidCharacters,
                    m_maxLength);
            }
        }

        adjustHeightToContents(m_maxEditorHeight);
    });
}

void FilenameEditor::setMaxLength(int maxLength)
{
    m_maxLength = qMax(0, maxLength);
}

void FilenameEditor::setMaxEditorHeight(int maxHeight)
{
    m_maxEditorHeight = maxHeight;
}

void FilenameEditor::setInitialText(const QString& text, const QString& fullFileName, bool isDirectory)
{
    {
        QSignalBlocker blocker(this);
        setPlainText(text);
        applyCenteredFormat();
        m_originalText = text;
    }
    adjustHeightToContents(m_maxEditorHeight);

    QTextCursor cursor(document());
    if (isDirectory) {
        cursor.select(QTextCursor::Document);
    } else {
        QFileInfo info(fullFileName);
        const QString base = info.completeBaseName();
        if (!base.isEmpty() && text.startsWith(base)) {
            cursor.setPosition(0);
            cursor.setPosition(base.length(), QTextCursor::KeepAnchor);
        } else {
            cursor.select(QTextCursor::Document);
        }
    }
    setTextCursor(cursor);
}

QString FilenameEditor::text() const
{
    return toPlainText().replace('\n', "").replace('\r', "");
}

int FilenameEditor::heightForText(const QString& text, const QFont& font, int width, int maxHeight)
{
    QTextDocument doc;
    doc.setDocumentMargin(0);
    doc.setDefaultFont(font);

    QTextOption textOption = doc.defaultTextOption();
    textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    textOption.setAlignment(Qt::AlignHCenter);
    doc.setDefaultTextOption(textOption);

    doc.setTextWidth(qMax(1, width - 2));
    doc.setPlainText(text);

    const int frame = 2;
    const int docHeight = qCeil(doc.documentLayout()->documentSize().height());
    const int desiredHeight = docHeight + frame + 2;
    const int minHeight = QFontMetrics(font).lineSpacing() + frame + 2;
    if (maxHeight > 0) {
        return qMax(minHeight, qMin(maxHeight, desiredHeight));
    }
    return qMax(minHeight, desiredHeight);
}

void FilenameEditor::adjustHeightToContents(int maxHeight)
{
    document()->setTextWidth(qMax(1, viewport()->width()));
    const int effectiveMax = (maxHeight > 0) ? maxHeight : m_maxEditorHeight;
    const int clampedHeight = heightForText(toPlainText(), font(), width(), effectiveMax);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    resize(width(), clampedHeight);
    ensureCursorVisible();
}

void FilenameEditor::applyCenteredFormat()
{
    QTextCursor cursor(document());
    cursor.select(QTextCursor::Document);
    QTextBlockFormat format;
    format.setAlignment(Qt::AlignHCenter);
    cursor.mergeBlockFormat(format);
    setTextCursor(cursor);
}

void FilenameEditor::insertFromMimeData(const QMimeData* source)
{
    if (!source || !source->hasText()) {
        return;
    }

    bool hadInvalid = false;
    QString sanitized = sanitizeFilenameChars(source->text(), &hadInvalid);

    QTextCursor cursor = textCursor();
    const int currentLen = toPlainText().size();
    const int selectedLen = qAbs(cursor.selectionEnd() - cursor.selectionStart());
    const int remaining = qMax(0, m_maxLength - (currentLen - selectedLen));

    bool wasTruncated = false;
    if (sanitized.size() > remaining) {
        sanitized = sanitized.left(remaining);
        wasTruncated = true;
    }

    const bool prevSuppress = m_suppressRejectFeedback;
    m_suppressRejectFeedback = true;
    if (!sanitized.isEmpty() || selectedLen > 0) {
        cursor.insertText(sanitized);
        setTextCursor(cursor);
    }
    m_suppressRejectFeedback = prevSuppress;

    if (hadInvalid || wasTruncated) {
        MessageBeep(MB_OK);
        emit inputRejected(
            wasTruncated ? InputRejectReason::MaxLengthExceeded : InputRejectReason::InvalidCharacters,
            m_maxLength);
    }
}

void FilenameEditor::keyPressEvent(QKeyEvent* event)
{
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        !(event->modifiers() & Qt::ShiftModifier)) {
        emit commitRequested();
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Escape) {
        emit cancelRequested();
        event->accept();
        return;
    }

    const Qt::KeyboardModifiers mods = event->modifiers();
    const bool hasShortcutModifier = (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) != 0;
    const QString keyText = event->text();
    if (!hasShortcutModifier && !keyText.isEmpty()) {
        // Allow standard editing control keys (Backspace, Delete, Tab, etc.)
        const int key = event->key();
        const bool isEditingControlKey =
            key == Qt::Key_Backspace ||
            key == Qt::Key_Delete ||
            key == Qt::Key_Tab ||
            key == Qt::Key_Backtab ||
            key == Qt::Key_Return ||
            key == Qt::Key_Enter ||
            key == Qt::Key_Escape;
        if (!isEditingControlKey) {
            bool hasIllegal = false;
            for (const QChar ch : keyText) {
                if (isIllegalWindowsFilenameChar(ch)) {
                    hasIllegal = true;
                    break;
                }
            }
            if (hasIllegal) {
                event->accept();
                MessageBeep(MB_OK);
                emit inputRejected(InputRejectReason::InvalidCharacters, m_maxLength);
                return;
            }

            const QTextCursor cursor = textCursor();
            const int currentLen = toPlainText().size();
            const int selectedLen = qAbs(cursor.selectionEnd() - cursor.selectionStart());
            const int remaining = qMax(0, m_maxLength - (currentLen - selectedLen));
            if (remaining <= 0) {
                event->accept();
                MessageBeep(MB_OK);
                emit inputRejected(InputRejectReason::MaxLengthExceeded, m_maxLength);
                return;
            }
        }
    }

    QTextEdit::keyPressEvent(event);
}

void FilenameEditor::focusOutEvent(QFocusEvent* event)
{
    QTextEdit::focusOutEvent(event);
    emit commitRequested();
}
