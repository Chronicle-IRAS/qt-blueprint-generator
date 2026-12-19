#pragma once

#include <QDialog>
#include <QStringList>

struct AiProviderSettings;
struct BlueprintDocument;
class QListWidget;

// A preview only. The window rechecks the selected work before each request.
class GenerationPlanDialog final : public QDialog
{
    Q_OBJECT
public:
    GenerationPlanDialog(const BlueprintDocument &document, const QString &workspace,
                         const QString &sourceIdentity, const AiProviderSettings &provider,
                         QWidget *parent = nullptr);
    QStringList selectedNodes() const;
    QString resumeNode() const { return m_resumeNode; }

    static bool canRequest(const QString &workspace, const QString &nodeId, const QString &identity);
    static bool accepted(const QString &workspace, const QString &nodeId, const QString &identity,
                         const QString &sessionId);

private:
    QListWidget *m_nodes;
    QString m_resumeNode;
};
