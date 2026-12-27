#pragma once
#include <QTextEdit>
#include <QKeyEvent>
#include <QFocusEvent>

class QMimeData;

class FilenameEditor : public QTextEdit {
    Q_OBJECT

public:
    enum class InputRejectReason {
        InvalidCharacters,
        MaxLengthExceeded
    };

    explicit FilenameEditor(QWidget* parent = nullptr);

    void setMaxLength(int maxLength);
    int maxLength() const { return m_maxLength; }
    void setMaxEditorHeight(int maxHeight);

    void setInitialText(const QString& text, const QString& fullFileName, bool isDirectory = false);
    QString text() const;
    void adjustHeightToContents(int maxHeight = -1);
    static int heightForText(const QString& text, const QFont& font, int width, int maxHeight = -1);

signals:
    void commitRequested();
    void cancelRequested();
    void inputRejected(FilenameEditor::InputRejectReason reason, int maxLength);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void insertFromMimeData(const QMimeData* source) override;

private:
    void applyCenteredFormat();
    QString m_originalText;
    int m_maxLength = 255;
    int m_maxEditorHeight = -1;
    bool m_suppressRejectFeedback = false;
};
