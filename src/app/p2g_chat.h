#pragma once

#include <QWidget>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

// This widget displays the current project session only. The editor remains the
// authority for every preview, provider request, save and review decision.
class P2GChat final : public QWidget
{
    Q_OBJECT

public:
    struct State {
        quint64 projectEpoch = 0;
        bool offline = true;
        bool canSuggest = false;
        bool canCheck = false;
        bool canGenerate = false;
        bool canCancel = false;
        bool modified = false;
        QString model;
        QString suggestionHint;
        QString generationHint;
        QString generateNode;
        QString reviewNode;
        QString retryNode;
        QString status;
        QString detail;
    };

    explicit P2GChat(QWidget *parent = nullptr);
    void setState(const State &state);
    quint64 promptRevision() const { return m_promptRevision; }
    void restorePrompt(const QString &prompt, bool useAi);
    void recordDraft(const QString &prompt, const QString &summary, bool useAi = false);
    void recordSuggestion(const QString &prompt, const QString &summary, bool useAi, bool fromChat = true);
    void recordReview(const QString &nodeId, const QString &relativePath, bool accepted);

signals:
    void suggestionRequested(const QString &prompt, bool useAi);
    void checkRequested();
    void generationRequested();
    void reviewRequested();
    void cancelRequested();
    void retryRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void retranslateUi();
    void refreshActions();
    void refreshComposer();
    void appendTurn(const QString &prompt, const QString &message);
    void clearSession();

    State m_state;
    quint64 m_promptRevision = 0;
    bool m_composing = false;
    bool m_followLatest = true;
    QLabel *m_title;
    QLabel *m_status;
    QLabel *m_welcome;
    QScrollArea *m_history;
    QVBoxLayout *m_turns;
    QPlainTextEdit *m_input;
    QComboBox *m_mode;
    QLabel *m_context;
    QPushButton *m_send;
    QPushButton *m_check;
    QPushButton *m_generate;
    QPushButton *m_review;
    QPushButton *m_cancel;
    QPushButton *m_retry;
};
