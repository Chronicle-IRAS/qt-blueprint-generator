#include "app/review_diff_model.h"

#include <QStringView>
#include <algorithm>
#include <cstddef>
#include <vector>

namespace {

enum class EditOp { Equal, Removed, Added };

// Hard upper bound on Myers edit distance so trace memory remains bounded (~8.4 MB max)
// even if a caller passes a very large maxEditDistance.
constexpr int kHardMaxEditDistance = 2048;

void emitHunk(const QStringList &leftLines, const QStringList &rightLines,
              QVector<int> &removedIndices, QVector<int> &addedIndices,
              QVector<ReviewDiffRow> &outRows)
{
    const int paired = std::min(removedIndices.size(), addedIndices.size());
    for (int i = 0; i < paired; ++i) {
        const int li = removedIndices[i];
        const int ri = addedIndices[i];
        outRows.append(ReviewDiffRow{
            li + 1,
            ri + 1,
            leftLines[li],
            rightLines[ri],
            ReviewDiffRowKind::Modified,
        });
    }
    for (int i = paired; i < removedIndices.size(); ++i) {
        const int li = removedIndices[i];
        outRows.append(ReviewDiffRow{
            li + 1,
            std::nullopt,
            leftLines[li],
            QString(),
            ReviewDiffRowKind::Removed,
        });
    }
    for (int i = paired; i < addedIndices.size(); ++i) {
        const int ri = addedIndices[i];
        outRows.append(ReviewDiffRow{
            std::nullopt,
            ri + 1,
            QString(),
            rightLines[ri],
            ReviewDiffRowKind::Added,
        });
    }
    removedIndices.clear();
    addedIndices.clear();
}

void appendBoundedFallbackMiddle(const QStringList &leftLines, const QStringList &rightLines,
                                 int prefix, int midN, int midM, QVector<ReviewDiffRow> &outRows)
{
    const int paired = std::min(midN, midM);
    for (int i = 0; i < paired; ++i) {
        const int li = prefix + i;
        const int ri = prefix + i;
        const auto kind = (leftLines[li] == rightLines[ri]) ? ReviewDiffRowKind::Context
                                                            : ReviewDiffRowKind::Modified;
        outRows.append(ReviewDiffRow{
            li + 1,
            ri + 1,
            leftLines[li],
            rightLines[ri],
            kind,
        });
    }
    for (int i = paired; i < midN; ++i) {
        const int li = prefix + i;
        outRows.append(ReviewDiffRow{
            li + 1,
            std::nullopt,
            leftLines[li],
            QString(),
            ReviewDiffRowKind::Removed,
        });
    }
    for (int i = paired; i < midM; ++i) {
        const int ri = prefix + i;
        outRows.append(ReviewDiffRow{
            std::nullopt,
            ri + 1,
            QString(),
            rightLines[ri],
            ReviewDiffRowKind::Added,
        });
    }
}

bool runBoundedMyers(const QStringList &leftLines, const QStringList &rightLines,
                     int prefix, int midN, int midM, int maxEditDistance,
                     std::vector<EditOp> &outOps)
{
    const int effectiveMaxD = std::clamp(maxEditDistance, 0, std::min(midN + midM, kHardMaxEditDistance));
    const int offset = effectiveMaxD;
    std::vector<int> v(static_cast<std::size_t>(2 * effectiveMaxD + 1), 0);

    // Compact triangular storage: step d stores the d + 1 diagonals k = -d, -d+2, ..., +d
    // starting at base = d * (d + 1) / 2.
    std::vector<int> trace;
    trace.reserve(static_cast<std::size_t>(std::min(effectiveMaxD, 64) + 1)
                  * static_cast<std::size_t>(std::min(effectiveMaxD, 64) + 2) / 2);

    int foundD = -1;
    for (int d = 0; d <= effectiveMaxD; ++d) {
        for (int k = -d; k <= d; k += 2) {
            int x = 0;
            if (d == 0) {
                x = 0;
            } else if (k == -d || (k != d && v[static_cast<std::size_t>(k - 1 + offset)]
                                             < v[static_cast<std::size_t>(k + 1 + offset)])) {
                x = v[static_cast<std::size_t>(k + 1 + offset)];
            } else {
                x = v[static_cast<std::size_t>(k - 1 + offset)] + 1;
            }
            int y = x - k;
            while (x < midN && y < midM && leftLines[prefix + x] == rightLines[prefix + y]) {
                ++x;
                ++y;
            }
            v[static_cast<std::size_t>(k + offset)] = x;
            if (x == midN && y == midM) {
                foundD = d;
                break;
            }
        }
        if (foundD >= 0) {
            break;
        }
        // Snapshot step d for backtracking (only steps 0..foundD-1 are needed).
        for (int k = -d; k <= d; k += 2) {
            trace.push_back(v[static_cast<std::size_t>(k + offset)]);
        }
    }

    if (foundD < 0) {
        return false;
    }

    auto traceAt = [&trace](int step, int k) -> int {
        const std::size_t base = static_cast<std::size_t>(step) * static_cast<std::size_t>(step + 1) / 2;
        return trace[base + static_cast<std::size_t>((k + step) / 2)];
    };

    outOps.clear();
    outOps.reserve(static_cast<std::size_t>(midN + midM));

    int x = midN;
    int y = midM;
    for (int d = foundD; d > 0; --d) {
        const int k = x - y;
        int prevK = 0;
        if (k == -d || (k != d && traceAt(d - 1, k - 1) < traceAt(d - 1, k + 1))) {
            prevK = k + 1;
        } else {
            prevK = k - 1;
        }
        const int prevX = traceAt(d - 1, prevK);
        const int prevY = prevX - prevK;

        while (x > prevX && y > prevY) {
            outOps.push_back(EditOp::Equal);
            --x;
            --y;
        }
        if (prevK == k + 1) {
            outOps.push_back(EditOp::Added);
        } else {
            outOps.push_back(EditOp::Removed);
        }
        x = prevX;
        y = prevY;
    }
    while (x > 0 && y > 0) {
        outOps.push_back(EditOp::Equal);
        --x;
        --y;
    }

    std::reverse(outOps.begin(), outOps.end());
    return true;
}

} // namespace

QStringList splitReviewLines(const QString &text)
{
    if (text.isEmpty()) {
        return {};
    }
    QStringView view(text);
    if (view.endsWith(QLatin1Char('\n'))) {
        view.chop(1);
    }

    QStringList lines;
    qsizetype start = 0;
    while (true) {
        const qsizetype newline = view.indexOf(QLatin1Char('\n'), start);
        if (newline < 0) {
            lines.append(view.mid(start).toString());
            break;
        }
        lines.append(view.mid(start, newline - start).toString());
        start = newline + 1;
    }
    return lines;
}

ReviewDiffResult computeReviewDiff(const QString &leftText, const QString &rightText,
                                   int maxEditDistance)
{
    ReviewDiffResult result;
    const QStringList leftLines = splitReviewLines(leftText);
    const QStringList rightLines = splitReviewLines(rightText);

    const int n = static_cast<int>(leftLines.size());
    const int m = static_cast<int>(rightLines.size());

    int prefix = 0;
    while (prefix < n && prefix < m && leftLines[prefix] == rightLines[prefix]) {
        ++prefix;
    }

    int suffix = 0;
    while (suffix < (n - prefix) && suffix < (m - prefix)
           && leftLines[n - 1 - suffix] == rightLines[m - 1 - suffix]) {
        ++suffix;
    }

    const int midN = n - prefix - suffix;
    const int midM = m - prefix - suffix;

    result.rows.reserve(std::max(n, m));

    for (int i = 0; i < prefix; ++i) {
        result.rows.append(ReviewDiffRow{
            i + 1,
            i + 1,
            leftLines[i],
            rightLines[i],
            ReviewDiffRowKind::Context,
        });
    }

    if (midN == 0 && midM > 0) {
        for (int j = 0; j < midM; ++j) {
            const int ri = prefix + j;
            result.rows.append(ReviewDiffRow{
                std::nullopt,
                ri + 1,
                QString(),
                rightLines[ri],
                ReviewDiffRowKind::Added,
            });
        }
    } else if (midM == 0 && midN > 0) {
        for (int i = 0; i < midN; ++i) {
            const int li = prefix + i;
            result.rows.append(ReviewDiffRow{
                li + 1,
                std::nullopt,
                leftLines[li],
                QString(),
                ReviewDiffRowKind::Removed,
            });
        }
    } else if (midN > 0 && midM > 0) {
        std::vector<EditOp> ops;
        if (runBoundedMyers(leftLines, rightLines, prefix, midN, midM, maxEditDistance, ops)) {
            int li = prefix;
            int ri = prefix;
            QVector<int> removedIndices;
            QVector<int> addedIndices;
            for (const EditOp op : ops) {
                switch (op) {
                case EditOp::Equal:
                    emitHunk(leftLines, rightLines, removedIndices, addedIndices, result.rows);
                    result.rows.append(ReviewDiffRow{
                        li + 1,
                        ri + 1,
                        leftLines[li],
                        rightLines[ri],
                        ReviewDiffRowKind::Context,
                    });
                    ++li;
                    ++ri;
                    break;
                case EditOp::Removed:
                    removedIndices.append(li++);
                    break;
                case EditOp::Added:
                    addedIndices.append(ri++);
                    break;
                }
            }
            emitHunk(leftLines, rightLines, removedIndices, addedIndices, result.rows);
        } else {
            result.boundedFallback = true;
            appendBoundedFallbackMiddle(leftLines, rightLines, prefix, midN, midM, result.rows);
        }
    }

    for (int i = 0; i < suffix; ++i) {
        const int li = n - suffix + i;
        const int ri = m - suffix + i;
        result.rows.append(ReviewDiffRow{
            li + 1,
            ri + 1,
            leftLines[li],
            rightLines[ri],
            ReviewDiffRowKind::Context,
        });
    }

    // Preserve trailing-newline-only differences so identical line arrays after stripping
    // one trailing '\n' never hide a real raw-text difference.
    if (midN == 0 && midM == 0 && leftText != rightText && !result.rows.isEmpty()) {
        result.rows.last().kind = ReviewDiffRowKind::Modified;
    }

    return result;
}
