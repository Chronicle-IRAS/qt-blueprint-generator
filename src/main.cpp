#include <QApplication>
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
    mainWindow.show();

    return application.exec();
}
