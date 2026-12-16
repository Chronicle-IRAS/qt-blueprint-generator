#include "generation/review_feedback_formatter.h"

#include "generation/workspace_io.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

namespace {
constexpr int kMaxExcerptChars = 4000;
constexpr int kMaxCommentChars = 4000;
constexpr int kMaxContextBytes = 16384;

// 1-based inclusive range, clamped to the available line count; empty for an invalid range.
QStringList excerptLines(const QByteArray &content, int firstLine, int lastLine)
{
    const QStringList all = QString::fromUtf8(content).split(QLatin1Char('\n'));
    QStringList selected;
    if (firstLine < 1 || lastLine < firstLine)
        return selected;
    const int from = firstLine - 1;
    const int to = lastLine - 1;
    for (int i = from; i <= to && i < all.size(); ++i)
        selected.append(all.at(i));
    return selected;
}
}

std::optional<QString> ReviewFeedbackFormatter::compose(const QString &workspace,
                                                       const ReviewSession &session,
                                                       QString *error)
{
    if (session.versions.isEmpty()) {
        if (error) *error = QStringLiteral("Review session has no version");
        return std::nullopt;
    }
    const ReviewVersion &latest = session.versions.last();
    if (latest.submissionId.isEmpty()) {
        if (error) *error = QStringLiteral("Review session is not submitted");
        return std::nullopt;
    }

    QVector<ReviewComment> selected;
    for (const ReviewComment &comment : session.comments) {
        if (comment.submissionId == latest.submissionId)
            selected.append(comment);
    }

    QJsonObject reviewedVersion;
    reviewedVersion.insert(QStringLiteral("generationId"), latest.generationId);
    reviewedVersion.insert(QStringLiteral("parentGenerationId"), latest.parentGenerationId);
    reviewedVersion.insert(QStringLiteral("submissionId"), latest.submissionId);
    reviewedVersion.insert(QStringLiteral("blueprintSha256"), session.blueprintSha256);
    reviewedVersion.insert(QStringLiteral("sourceIdentitySha256"),
                           WorkspaceIo::sha256(session.sourceIdentity.toUtf8()));
    reviewedVersion.insert(QStringLiteral("sessionId"), session.id);
    reviewedVersion.insert(QStringLiteral("revision"), session.revision);
    reviewedVersion.insert(QStringLiteral("summary"), latest.summary);

    QJsonArray comments;
    for (const ReviewComment &comment : selected) {
        QString text = comment.text;
        if (text.size() > kMaxCommentChars)
            text = text.left(kMaxCommentChars) + QStringLiteral(" (truncated)");

        QString readError;
        const ReviewFile anchorFile{comment.anchor.relativePath, comment.anchor.candidateSha256, {}, {}};
        const std::optional<QByteArray> excerptContent =
            ReviewStore::readCandidate(workspace, session.nodeId, comment.anchor.generationId,
                                       anchorFile, &readError);
        if (!excerptContent) {
            if (error) *error = QStringLiteral("Reviewed candidate snapshot changed");
            return std::nullopt;
        }
        QString excerpt = excerptLines(*excerptContent, comment.anchor.firstLine,
                                       comment.anchor.lastLine).join(QLatin1Char('\n'));
        if (excerpt.size() > kMaxExcerptChars)
            excerpt = excerpt.left(kMaxExcerptChars) + QStringLiteral("\n (excerpt truncated)");

        QJsonObject commentObject;
        commentObject.insert(QStringLiteral("id"), comment.id);
        commentObject.insert(QStringLiteral("path"), comment.anchor.relativePath);
        commentObject.insert(QStringLiteral("sha256"), comment.anchor.candidateSha256);
        commentObject.insert(QStringLiteral("firstLine"), comment.anchor.firstLine);
        commentObject.insert(QStringLiteral("lastLine"), comment.anchor.lastLine);
        commentObject.insert(QStringLiteral("text"), text);
        commentObject.insert(QStringLiteral("excerpt"), excerpt);
        comments.append(commentObject);
    }

    QJsonArray files;
    for (const ReviewFile &file : latest.files) {
        QString readError;
        const std::optional<QByteArray> content =
            ReviewStore::readCandidate(workspace, session.nodeId, latest.generationId, file, &readError);
        if (!content) {
            if (error) *error = QStringLiteral("Reviewed candidate snapshot changed");
            return std::nullopt;
        }
        QString text = QString::fromUtf8(*content);
        bool truncated = false;
        const QByteArray utf8 = text.toUtf8();
        if (utf8.size() > kMaxContextBytes) {
            truncated = true;
            int cut = kMaxContextBytes;
            while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut)) & 0xC0) == 0x80)
                --cut;
            text = QString::fromUtf8(utf8.left(cut));
        }
        if (truncated)
            text += QStringLiteral("\n// (content truncated)");

        QJsonObject fileObject;
        fileObject.insert(QStringLiteral("path"), file.relativePath);
        fileObject.insert(QStringLiteral("sha256"), file.candidateSha256);
        fileObject.insert(QStringLiteral("content"), text);
        files.append(fileObject);
    }

    QJsonObject root;
    root.insert(QStringLiteral("reviewedVersion"), reviewedVersion);
    root.insert(QStringLiteral("comments"), comments);
    root.insert(QStringLiteral("files"), files);

    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}
