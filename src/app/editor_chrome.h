#pragma once

#include "ui/theme.h"

#include <QAction>
#include <QDir>
#include <QSettings>
#include <QSyntaxHighlighter>
#include <QToolBar>
#include <QToolButton>

namespace EditorChrome {

// Only remember a directory. Opening a recent project still requires the user
// to confirm the node library through the normal Open dialog.
inline QStringList recentDirectories(const QString &opened = {})
{
    QSettings settings;
    const auto key = QStringLiteral("ui/recentProjects");
    auto paths = settings.value(key).toStringList();
    paths.removeIf([](const QString &path) { return !QDir::isAbsolutePath(path); });
    if (!opened.isEmpty() && QDir::isAbsolutePath(opened)) {
        paths.removeAll(opened);
        paths.prepend(opened);
        settings.setValue(key, paths.mid(0, 6));
    }
    return paths.mid(0, 6);
}

inline void tool(QToolBar *bar, QAction *action, EditorTheme::Icon icon, bool withText = false)
{
    auto *button = qobject_cast<QToolButton *>(bar->widgetForAction(action));
    const bool primary = button && button->property("role").toString() == "primary";
    if (button && !primary) button->setProperty("role", "quiet");
    action->setIcon(EditorTheme::icon(icon, primary));
    if (button && withText) button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}

// Keep the original process output intact for copying, searching and tests.
// Evaluate each complete block again as more chunks arrive, and on theme changes.
class LogHighlight final : public QSyntaxHighlighter
{
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

    void highlightBlock(const QString &line) override
    {
        const auto &colors = EditorTheme::colors();
        const auto has = [&line](const char *word) {
            return line.contains(QString::fromUtf8(word), Qt::CaseInsensitive);
        };
        if (has("error") || has("failed") || has("rejected") || has("失败") || has("错误") || has("拒绝"))
            setFormat(0, line.size(), EditorTheme::theme() == EditorTheme::Theme::Dark ? QColor("#ff9696") : QColor("#b42318"));
        else if (has("warning") || has("stderr") || has("警告"))
            setFormat(0, line.size(), colors.accent);
        else if (has("successfully") || has("成功"))
            setFormat(0, line.size(), colors.portCompatible);
    }
};

} // namespace EditorChrome
