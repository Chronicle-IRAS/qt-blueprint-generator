#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

enum class ReviewDiffRowKind { Context, Removed, Added, Modified };

struct ReviewDiffRow {
    std::optional<int> leftLine;   // 1-based line number in left text, or nullopt for filler
    std::optional<int> rightLine;  // 1-based line number in right text, or nullopt for filler
    QString leftText;
    QString rightText;
    ReviewDiffRowKind kind = ReviewDiffRowKind::Context;
};

struct ReviewDiffResult {
    QVector<ReviewDiffRow> rows;
    bool boundedFallback = false;
};

QStringList splitReviewLines(const QString &text);
ReviewDiffResult computeReviewDiff(const QString &leftText, const QString &rightText,
                                   int maxEditDistance = 512);
