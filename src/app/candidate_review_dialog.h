#pragma once

#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include <QDialog>
#include <functional>
#include <memory>

class CandidateReviewDialog final : public QDialog
{
    Q_OBJECT
public:
    // Optional guard rechecked before writing Accept/Reject/Cancel or refreshing previews.
    // Legacy callers omit it and preserve existing behavior untouched.
    using ContextGuard = std::function<bool(QString *error)>;
    CandidateReviewDialog(const BlueprintDocument &snapshot, const QString &workspace,
                          const QString &generationId, const GenerationResult &result,
                          QWidget *parent = nullptr,
                          ProjectScaffolder::Mode mode = ProjectScaffolder::Mode::ModulesOnly,
                          ContextGuard contextGuard = {});
    void invalidateContext();
    ~CandidateReviewDialog() override;
    void reject() override;
protected:
    void changeEvent(QEvent *event) override;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
