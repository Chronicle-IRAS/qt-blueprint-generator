#pragma once

#include "app/review_diff_model.h"

#include <QHash>
#include <QMap>
#include <QPlainTextEdit>
#include <QVector>
#include <QWidget>
#include <utility>

class QEvent;
class QInputMethodEvent;
class QMimeData;
class QTextBlock;
class QLabel;
class QPaintEvent;
class QResizeEvent;
class QScrollBar;
class QTableWidget;

class ReviewCodeEdit : public QPlainTextEdit
{
    Q_OBJECT
public:
    explicit ReviewCodeEdit(QWidget *parent = nullptr);
    int lineNumberAreaWidth() const;
    void setSourceText(const QString &text);
    QString sourceText() const;
    // One-based LF line, or zero for a continuation of the same source line.
    int lineNumberForBlock(const QTextBlock &block) const;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void insertFromMimeData(const QMimeData *data) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    class LineNumberArea;

    void paintLineNumberArea(QPaintEvent *event);
    void updateLineNumberAreaWidth(int newBlockCount = 0);
    void updateLineNumberArea(const QRect &rect, int dy);
    void updateLineNumberAreaGeometry();
    static QVector<int> literalPositions(QString text, int start);
    void trackEdit(int start, int removed, int added);

    LineNumberArea *m_lineNumberArea = nullptr;
    // QTextDocument represents LF and U+2029 identically. Only literal
    // separators need extra state to preserve source bytes and line numbers.
    QVector<int> m_literals;
    QVector<int> m_pending;
    QHash<int, QVector<int>> m_redo;
    QHash<int, QVector<int>> m_removed;
    int m_undoSteps = 0;
    QPair<int, int> m_inputRange{-1, 0}; // Start and replaced length during input method events.
};

class ReviewDiffWidget : public QWidget
{
    Q_OBJECT
public:
    explicit ReviewDiffWidget(QWidget *parent = nullptr);

    void setHeaders(const QString &leftTitle, const QString &rightTitle);
    void setDiff(const QString &leftText, const QString &rightText);
    const ReviewDiffResult &diffResult() const;

    void setLineCommentCounts(const QMap<int, int> &counts);
    void setHighlightedCandidateRange(int firstLine, int lastLine);
    void selectCandidateLines(int firstLine, int lastLine);
    std::pair<int, int> selectedCandidateLines() const;

    int candidateLineCount() const;
    int rowCount() const;

    void refreshTheme();
    void retranslate();

signals:
    void selectedCandidateLinesChanged(int firstLine, int lastLine);

protected:
    void changeEvent(QEvent *event) override;

private:
    class CodeDelegate;

    void applyHeaders();
    void applyRowStyles();
    void updateGutterWidths();
    void measureCodeWidths();
    void updateCodeScrollRange();
    void handleSelectionChanged();
    QString formatRightLineText(int line, int commentCount) const;

    QLabel *m_noticeLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QScrollBar *m_codeScrollBar = nullptr;
    CodeDelegate *m_leftCode = nullptr;
    CodeDelegate *m_rightCode = nullptr;

    ReviewDiffResult m_diff;
    QVector<int> m_candidateLineToRow;
    QMap<int, int> m_lineCommentCounts;
    int m_candidateLineCount = 0;

    bool m_customHeaders = false;
    QString m_leftTitle;
    QString m_rightTitle;

    std::pair<int, int> m_highlightedRange{0, 0};
    std::pair<int, int> m_lastEmittedSelection{0, 0};
    bool m_refreshingTheme = false;
};
