#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>

#include "app/main_window.h"
#include "ui/theme.h"

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    application.setWindowIcon(QIcon(QStringLiteral(":/resources/BlueprintEditor.png")));
    EditorTheme::apply(application);
    QCoreApplication::setOrganizationName(QStringLiteral("QtBlueprintGenerator"));
    QCoreApplication::setApplicationName(QStringLiteral("BlueprintEditor"));
    MainWindow mainWindow;
#ifdef Q_OS_WIN
    const QDir reader(QCoreApplication::applicationDirPath() + QStringLiteral("/v2-reader"));
    const auto node = reader.filePath(QStringLiteral("node.exe"));
    if (QFileInfo(node).isFile()) {
        mainWindow.setV2ReaderConfiguration(node, reader.filePath(QStringLiteral("tools/schema-contracts/blueprint-reader-cli.js")));
    }
#endif
    mainWindow.show();

    return application.exec();
}
