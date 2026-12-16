#pragma once

#include "generation/review_store.h"

#include <QString>
#include <optional>

class ReviewFeedbackFormatter final
{
public:
    // Deterministic, bounded feedback block for the latest submitted version of `session`.
    // Callers must already verify `session` is the current frozen submission via ReviewStore.
    // Returns nullopt (with a non-empty *error) when the session has no version or the
    // latest version has no submissionId.
    static std::optional<QString> compose(const QString &workspace,
                                          const ReviewSession &session,
                                          QString *error = nullptr);

    ReviewFeedbackFormatter() = delete;
};
