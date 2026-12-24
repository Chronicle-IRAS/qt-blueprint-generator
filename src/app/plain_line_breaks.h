#pragma once

#include <QKeyEvent>
#include <QPlainTextEdit>

// Qt inserts U+2028 for Shift+Enter. These editors save their raw text, so the
// character would reach the file. Insert an ordinary line break instead.
class PlainLineBreaks final : public QObject
{
public:
    explicit PlainLineBreaks(QPlainTextEdit *editor) : QObject(editor) { editor->installEventFilter(this); }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::KeyPress
            || !static_cast<QKeyEvent *>(event)->matches(QKeySequence::InsertLineSeparator)) return false;
        auto *editor = static_cast<QPlainTextEdit *>(watched);
        if (editor->isReadOnly()) return false;
        editor->insertPlainText(QStringLiteral("\n"));
        editor->ensureCursorVisible();
        return true;
    }
};
