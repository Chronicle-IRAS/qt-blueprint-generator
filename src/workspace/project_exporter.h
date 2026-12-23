#pragma once

#include <QString>

class ProjectExporter final
{
public:
    enum class InvalidPath { None, Workspace, Target };

    static bool exportProject(const QString &workspacePath, const QString &targetPath,
                              QString *error = nullptr, InvalidPath *invalidPath = nullptr);

    ProjectExporter() = delete;
};
