#pragma once

#include "app/blueprint_suggestion_dialog.h"
#include "app/project_paths.h"

#include <memory>

// A home request has no access to the active project's source, layout or edits.
// Only the reader's confirmed proposal can be handed to a fresh project.
class P2GDraft final : public QObject
{
    Q_OBJECT
public:
    P2GDraft(BlueprintSuggestionContext context, QString prompt, bool useAi, QWidget *window);
    void start();
    static QString suggestParentDirectory();

    QString prompt() const { return m_prompt; }
    QString summary() const { return m_summary; }
    bool useAi() const { return m_useAi; }
    QString projectId() const { return m_projectId; }
    QString projectName() const { return m_projectName; }
    QString targetId() const;
    QJsonObject registry() const { return m_context.registry; }
    QJsonArray edits() const { return m_edits; }
    std::unique_ptr<ProjectPaths> takePaths() { return std::move(m_paths); }

    bool matchesProject(const QString &directory, const QJsonObject &baseline,
                        const QJsonObject &registry) const;
    bool matchesPreview(const QJsonObject &reply) const;

signals:
    void finished(bool confirmed, const QString &error);

private:
    void showSuggestion(const QJsonObject &baseline);
    void chooseLocation();
    bool matchesDocument(const QJsonObject &reply, const QJsonObject &original) const;

    QWidget *const m_window;
    BlueprintSuggestionContext m_context;
    QString m_prompt, m_summary;
    bool m_useAi;
    QString m_projectId, m_projectName, m_directoryKey;
    QJsonObject m_preview;
    QJsonArray m_edits;
    std::unique_ptr<ProjectPaths> m_paths;
};
