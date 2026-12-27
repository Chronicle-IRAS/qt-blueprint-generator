#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>

#include "app/main_window.h"
#include "ui/theme.h"

#ifdef Q_OS_WIN
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"

#include <QFile>
#include <QJsonDocument>
#include <QSettings>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QTimer>

namespace {
int checkWindowsPreview(QApplication &application, const QString &node, const QString &entry)
{
    if (application.platformName() != QStringLiteral("windows")
        || !QFileInfo(node).isFile() || !QFileInfo(entry).isFile())
        return 2;

    // Exercise the deployed Windows TLS backend without making a connection.
    const auto schannel = QStringLiteral("schannel");
    if (!QSslSocket::setActiveBackend(schannel) || !QSslSocket::supportsSsl()
        || QSslSocket::activeBackend() != schannel)
        return 6;

    // Keep the preview check independent of the editor's real settings and projects.
    QTemporaryDir temp;
    if (!temp.isValid())
        return 3;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, temp.path());
    MainWindow window;
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.show();

    QFile bundle(BlueprintV2ProjectDialog::builtInBundlePath());
    if (!bundle.open(QIODevice::ReadOnly))
        return 4;
    BlueprintV2Reader reader;
    reader.setConfiguration(node, entry);
    QObject::connect(&reader, &BlueprintV2Reader::finished, &window,
                     [&application, &window](const QJsonObject &reply, const QString &error) {
        const auto result = reply.value("result").toObject();
        const bool ready = window.isVisible() && error.isEmpty() && result["status"] == "catalog"
            && !result["nodes"].toArray().isEmpty() && !result["targets"].toArray().isEmpty();
        application.exit(ready ? 0 : 5);
    });
    const auto registry = QJsonDocument::fromJson(bundle.readAll()).object();
    // A broken runtime can fail synchronously. Start after exec() so exit()
    // handles such failures too, instead of waiting on an empty event loop.
    QTimer::singleShot(0, &reader, [&reader, registry] { reader.catalog(registry); });
    return application.exec();
}
}
#endif

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    application.setWindowIcon(QIcon(QStringLiteral(":/resources/BlueprintEditor.png")));
    EditorTheme::apply(application);
    QCoreApplication::setOrganizationName(QStringLiteral("QtBlueprintGenerator"));
    QCoreApplication::setApplicationName(QStringLiteral("BlueprintEditor"));
#ifdef Q_OS_WIN
    const QDir reader(QCoreApplication::applicationDirPath() + QStringLiteral("/v2-reader"));
    const auto node = reader.filePath(QStringLiteral("node.exe"));
    const auto entry = reader.filePath(QStringLiteral("tools/schema-contracts/blueprint-reader-cli.js"));
    if (application.arguments().contains(QStringLiteral("--check-windows-preview")))
        return checkWindowsPreview(application, node, entry);
#endif
    MainWindow mainWindow;
#ifdef Q_OS_WIN
    if (QFileInfo(node).isFile())
        mainWindow.setV2ReaderConfiguration(node, entry);
#endif
    mainWindow.show();

    return application.exec();
}
