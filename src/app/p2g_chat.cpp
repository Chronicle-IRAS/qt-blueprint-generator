#include "app/p2g_chat.h"

#include "app/p2g_style.h"
#include "app/plain_line_breaks.h"

#include <QAbstractTextDocumentLayout>
#include <QComboBox>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextEdit>
#include <QVBoxLayout>

namespace {
// The surrounding transcript owns scrolling. A read-only text document keeps
// long unbroken paths and identifiers selectable and wraps them without edits.
class Paragraph final : public QTextEdit
{
public:
    using QTextEdit::QTextEdit;
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

QLabel *label(QWidget *parent, const QString &name, const QString &role)
{
    auto *result = new QLabel(parent);
    result->setObjectName(name);
    result->setTextFormat(Qt::PlainText);
    result->setMinimumWidth(1);
    result->setProperty("role", role);
    return result;
}

void caption(QLabel *label, const QString &text, const QString &detail = {})
{
    label->setAccessibleName(text);
    label->setText(label->fontMetrics().elidedText(text, Qt::ElideRight, label->contentsRect().width()));
    const auto tip = detail.isEmpty() ? text : text + QLatin1Char('\n') + detail;
    label->setToolTip(tip.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
}

void buttonText(QPushButton *button, const QString &text, const QString &tip, bool compact)
{
    button->setText(compact ? QString() : text);
    button->setAccessibleName(text);
    button->setToolTip(tip.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
}
}

P2GChat::P2GChat(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("p2gChat"));
    setAttribute(Qt::WA_StyledBackground);
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *panel = new QWidget(this);
    panel->setMaximumWidth(760);
    outer->addWidget(panel);

    auto *body = new QVBoxLayout(panel);
    body->setContentsMargins(12, 8, 12, 10);
    body->setSpacing(5);
    auto *header = new QHBoxLayout;
    header->setSpacing(4);
    m_title = label(panel, "p2gChatTitle", "title");
    header->addWidget(m_title, 1);
    const auto action = [panel, header](const QString &name, P2GStyle::Icon icon) {
        auto *button = new QPushButton(panel);
        button->setObjectName(name);
        button->setProperty("role", "tool");
        button->setIcon(P2GStyle::icon(icon));
        button->setIconSize(QSize(17, 17));
        header->addWidget(button);
        return button;
    };
    m_check = action("p2gChatCheck", P2GStyle::Icon::Save);
    m_generate = action("p2gChatGenerate", P2GStyle::Icon::Box);
    m_review = action("p2gChatReview", P2GStyle::Icon::Review);
    m_cancel = action("p2gChatCancel", P2GStyle::Icon::Close);
    m_retry = action("p2gChatRetry", P2GStyle::Icon::Refresh);
    connect(m_check, &QPushButton::clicked, this, &P2GChat::checkRequested);
    connect(m_generate, &QPushButton::clicked, this, &P2GChat::generationRequested);
    connect(m_review, &QPushButton::clicked, this, &P2GChat::reviewRequested);
    connect(m_cancel, &QPushButton::clicked, this, &P2GChat::cancelRequested);
    connect(m_retry, &QPushButton::clicked, this, &P2GChat::retryRequested);
    body->addLayout(header);
    m_status = label(panel, "p2gChatStatus", "muted");
    body->addWidget(m_status);

    m_history = new QScrollArea(panel);
    m_history->setObjectName("p2gChatHistory");
    m_history->setProperty("role", "clear");
    m_history->setFrameShape(QFrame::NoFrame);
    m_history->setWidgetResizable(true);
    m_history->setMinimumSize(1, 1);
    m_history->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget;
    m_turns = new QVBoxLayout(content);
    m_turns->setAlignment(Qt::AlignTop);
    m_turns->setContentsMargins(1, 6, 2, 8);
    m_turns->setSpacing(16);
    m_welcome = label(content, "p2gChatWelcome", "muted");
    m_welcome->setWordWrap(true);
    m_turns->addWidget(m_welcome);
    m_history->setWidget(content);
    body->addWidget(m_history, 1);
    auto *bar = m_history->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, this, [this, bar](int, int maximum) {
        if (m_followLatest)
            bar->setValue(maximum);
    });
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int value) {
        m_followLatest = value == bar->maximum();
    });

    auto *composer = new QFrame(panel);
    composer->setObjectName("p2gChatComposer");
    composer->setProperty("role", "composer");
    auto *compose = new QVBoxLayout(composer);
    compose->setContentsMargins(8, 6, 8, 8);
    compose->setSpacing(4);
    m_input = new QPlainTextEdit(composer);
    m_input->setObjectName("p2gChatInput");
    m_input->setProperty("role", "message");
    m_input->setFrameShape(QFrame::NoFrame);
    m_input->setMinimumSize(1, 32);
    m_input->setTabChangesFocus(true);
    compose->addWidget(m_input);
    auto *footer = new QHBoxLayout;
    m_mode = new QComboBox(composer);
    m_mode->setObjectName("p2gChatMode");
    m_mode->setProperty("role", "tool");
    m_mode->addItems({QString(), QString()});
    m_mode->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    footer->addWidget(m_mode);
    m_context = label(composer, "p2gChatContext", "muted");
    footer->addWidget(m_context, 1);
    m_send = new QPushButton(composer);
    m_send->setObjectName("p2gChatSend");
    m_send->setProperty("role", "primary");
    m_send->setIcon(P2GStyle::icon(P2GStyle::Icon::ArrowUp, P2GStyle::Tone::OnPrimary));
    m_send->setIconSize(QSize(18, 18));
    footer->addWidget(m_send);
    compose->addLayout(footer);
    body->addWidget(composer);

    m_input->installEventFilter(this);
    new PlainLineBreaks(m_input);
    m_status->installEventFilter(this);
    m_context->installEventFilter(this);
    const auto changed = [this] {
        ++m_promptRevision;
        refreshComposer();
    };
    connect(m_input, &QPlainTextEdit::textChanged, this, changed);
    connect(m_mode, &QComboBox::currentIndexChanged, this, changed);
    connect(m_send, &QPushButton::clicked, this, [this] {
        // Keep the prompt until a verified preview has been applied.
        if (m_send->isEnabled() && !m_composing)
            emit suggestionRequested(m_input->toPlainText().trimmed(), m_mode->currentIndex() == 1);
    });
    setFocusProxy(m_input);
    retranslateUi();
}

void P2GChat::setState(const State &state)
{
    if (state.projectEpoch != m_state.projectEpoch)
        clearSession();
    m_state = state;
    if (state.offline)
        m_mode->setCurrentIndex(0);
    refreshActions();
    refreshComposer();
}

void P2GChat::restorePrompt(const QString &prompt, bool useAi)
{
    m_mode->setCurrentIndex(useAi && !m_state.offline ? 1 : 0);
    m_input->setPlainText(prompt);
    m_input->moveCursor(QTextCursor::End);
    if (isVisible())
        m_input->setFocus();
}

void P2GChat::recordDraft(const QString &prompt, const QString &summary, bool useAi)
{
    appendTurn(prompt, tr("Draft opened in the workbench.") + QLatin1Char('\n') + summary);
    restorePrompt({}, useAi);
}

void P2GChat::recordSuggestion(const QString &prompt, const QString &summary, bool useAi, bool fromChat)
{
    appendTurn(prompt, tr("Blueprint updated.") + QLatin1Char('\n') + summary);
    if (fromChat)
        restorePrompt({}, useAi);
}

void P2GChat::recordReview(const QString &nodeId, const QString &relativePath, bool accepted)
{
    appendTurn({}, accepted ? tr("%1 · Applied %2").arg(nodeId, relativePath)
                            : tr("%1 · Rejected %2").arg(nodeId, relativePath));
}

void P2GChat::clearSession()
{
    m_followLatest = true;
    if (m_composing && m_input->hasFocus())
        QGuiApplication::inputMethod()->reset();
    m_composing = false;
    m_input->clear();
    m_mode->setCurrentIndex(0);
    while (m_turns->count() > 1) {
        auto *item = m_turns->takeAt(1);
        delete item->widget();
        delete item;
    }
    m_welcome->show();
}

void P2GChat::appendTurn(const QString &prompt, const QString &message)
{
    m_welcome->hide();
    auto *turn = new QWidget;
    turn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *layout = new QVBoxLayout(turn);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(5);
    const auto paragraph = [turn](const QString &name, const QString &role, const QString &text) {
        auto *line = new Paragraph(turn);
        line->setObjectName(name);
        line->setProperty("role", role);
        line->setReadOnly(true);
        line->setFrameShape(QFrame::NoFrame);
        line->setMinimumWidth(1);
        line->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        line->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        line->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        line->document()->setDocumentMargin(0);
        connect(line->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                line, [line](QSizeF size) {
            const int padding = line->height() - line->viewport()->height();
            line->setFixedHeight(qCeil(size.height()) + padding);
        });
        line->setPlainText(text);
        return line;
    };
    if (!prompt.isEmpty()) {
        auto *row = new QHBoxLayout;
        row->addSpacing(16);
        auto *bubble = paragraph("p2gChatBubble", "bubble", prompt);
        bubble->setMaximumWidth(bubble->fontMetrics().size(Qt::TextExpandTabs, prompt).width() + 32);
        row->addStretch();
        row->addWidget(bubble, 1);
        layout->addLayout(row);
        layout->addSpacing(6);
    }
    auto *author = label(turn, "p2gChatAuthor", "accent");
    author->setText(QStringLiteral("Blueprint"));
    author->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    layout->addWidget(author);
    layout->addWidget(paragraph("p2gChatMessage", {}, message.trimmed()));
    m_followLatest = true;
    m_turns->addWidget(turn);
    auto *bar = m_history->verticalScrollBar();
    bar->setValue(bar->maximum());
}

void P2GChat::retranslateUi()
{
    m_title->setText(tr("Project chat"));
    m_welcome->setText(tr("Describe a change to this blueprint. You can review each suggestion before applying it."));
    m_input->setPlaceholderText(tr("Describe a blueprint change…"));
    m_input->setAccessibleName(tr("Describe a blueprint change"));
    m_mode->setAccessibleName(tr("Suggestion mode"));
    m_mode->setItemText(0, tr("Local rules"));
    m_mode->setItemText(1, tr("Online AI"));
    m_send->setAccessibleName(tr("Preview suggestion"));
    refreshActions();
    refreshComposer();
}

void P2GChat::refreshActions()
{
    const bool generate = !m_state.modified && !m_state.offline && !m_state.canCancel;
    const bool review = !m_state.reviewNode.isEmpty();
    const bool retry = !m_state.retryNode.isEmpty();
    m_check->setVisible(m_state.modified);
    m_check->setEnabled(m_state.modified && m_state.canCheck);
    m_generate->setVisible(generate);
    m_generate->setEnabled(generate && m_state.canGenerate);
    m_review->setVisible(review);
    m_review->setEnabled(review);
    m_cancel->setVisible(m_state.canCancel);
    m_cancel->setEnabled(m_state.canCancel);
    m_retry->setVisible(retry);
    m_retry->setEnabled(retry);

    const int actions = int(generate || m_state.modified || m_state.canCancel) + int(review) + int(retry);
    const bool compact = width() < 155 + 120 * actions;
    buttonText(m_check, tr("Save and check"), tr("Save and check the blueprint"), compact);
    buttonText(m_generate, tr("Generate"), m_state.generationHint, compact);
    buttonText(m_review, tr("Review"), tr("Review code for %1").arg(m_state.reviewNode), compact);
    buttonText(m_retry, tr("Retry"), tr("Retry generation for %1").arg(m_state.retryNode), compact);
    buttonText(m_cancel, tr("Cancel"), tr("Cancel generation"), compact);

    QString status = m_state.status;
    if (status.isEmpty() && m_state.modified)
        status = tr("Unsaved blueprint changes");
    if (status.isEmpty() && !m_state.generateNode.isEmpty())
        status = tr("Code target · %1").arg(m_state.generateNode);
    m_status->setVisible(!status.isEmpty());
    caption(m_status, status, m_state.detail);
}

void P2GChat::refreshComposer()
{
    if (m_state.offline && m_mode->currentIndex() == 1) {
        const QSignalBlocker blocker(m_mode);
        m_mode->setCurrentIndex(0);
    }
    m_mode->setEnabled(!m_state.offline);
    const bool online = m_mode->currentIndex() == 1;
    const int length = m_input->document()->characterCount() - 1; // Exclude the final paragraph separator.
    const bool tooLong = length > 4096;
    const auto scope = online
        ? tr("Confirm before sending this request and blueprint details. Chat history and project files are excluded.")
        : tr("Local preview uses the current blueprint. No network request.");
    const auto context = online ? m_state.model : tr("On device");
    caption(m_context, tooLong ? tr("%1 / 4096").arg(length) : context, scope);
    m_mode->setToolTip(scope);
    m_send->setEnabled(m_state.canSuggest && !m_composing && !tooLong && !m_input->toPlainText().trimmed().isEmpty());
    m_send->setToolTip(tooLong ? tr("Limit the request to 4096 characters.")
                       : !m_state.canSuggest ? m_state.suggestionHint
                       : tr("Preview suggestion (Enter). Use Shift+Enter for a new line."));
}

bool P2GChat::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize && (watched == m_status || watched == m_context)) {
        auto *label = static_cast<QLabel *>(watched);
        label->setText(label->fontMetrics().elidedText(label->accessibleName(), Qt::ElideRight,
                                                     label->contentsRect().width()));
    }
    if (watched == m_input) {
        if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
            auto *frame = m_input->parentWidget();
            frame->setProperty("focused", event->type() == QEvent::FocusIn);
            frame->style()->unpolish(frame);
            frame->style()->polish(frame);
            frame->update();
        }
        if (event->type() == QEvent::InputMethod || event->type() == QEvent::FocusOut) {
            m_composing = event->type() == QEvent::InputMethod
                && !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
            refreshComposer();
        } else if (event->type() == QEvent::KeyPress && !m_composing) {
            auto *key = static_cast<QKeyEvent *>(event);
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
                && !(key->modifiers() & ~Qt::KeypadModifier)) {
                if (!key->isAutoRepeat())
                    m_send->click();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void P2GChat::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
}

void P2GChat::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    m_input->setMaximumHeight(height() < 275 ? 38 : 72);
    refreshActions();
    refreshComposer();
}
