#include "ai/ai_provider_settings.h"
#include "ai/fake_ai_client.h"
#include "ai/openai_compatible_client.h"
#include "ai_credential_test_store.h"
#include "ai_network_stub.h"
#include "blueprint/blueprint_serializer.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "workspace/project_exporter.h"

#include <QDirIterator>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QStandardPaths>
#include "app/ai_settings_dialog.h"
#include "app/main_window.h"

#include <QtTest/QtTest>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

namespace {

template<typename T>
T *requiredChild(QObject *parent, const char *objectName)
{
    T *child = parent->findChild<T *>(QString::fromLatin1(objectName));
    if (!child) {
        QTest::qFail(objectName, __FILE__, __LINE__);
    }
    return child;
}

struct FactoryProbe
{
    int calls = 0;
    AiProviderSettings settings;
    QPointer<FakeAiClient> client;
    AiClientError result;
    bool succeed = true;

    AiSettingsDialog::ClientFactory factory()
    {
        return [this](const AiProviderSettings &value, QObject *parent) {
            ++calls;
            settings = value;
            auto *fake = new FakeAiClient(parent);
            client = fake;
            if (succeed) {
                fake->setSuccessfulResponse(QByteArrayLiteral("ok"));
            } else {
                fake->setFailure(result);
            }
            return fake;
        };
    }
};

QStringList visibleTexts(const QDialog &dialog)
{
    QStringList texts;
    for (const QLabel *label : dialog.findChildren<QLabel *>()) {
        texts.append(label->text());
    }
    for (const QPushButton *button : dialog.findChildren<QPushButton *>()) {
        texts.append(button->text());
    }
    for (const QComboBox *combo : dialog.findChildren<QComboBox *>()) {
        for (int index = 0; index < combo->count(); ++index) {
            texts.append(combo->itemText(index));
        }
    }
    return texts;
}

QMap<QString, QVariant> settingsSnapshot()
{
    QSettings settings;
    QMap<QString, QVariant> snapshot;
    for (const QString &key : settings.allKeys()) {
        snapshot.insert(key, settings.value(key));
    }
    return snapshot;
}

} // namespace

class AiSettingsDialogTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanupTestCase();
    void mainWindowProvidesModalAiSettingsAction();
    void showsSecureDefaultsAndEnvironmentStatus();
    void savesValidDraftAndReopensIt();
    void cancelDoesNotPersistDraft();
    void invalidDraftDoesNotCreateClientOrPersist();
    void connectionTestUsesUnsavedDraftWithoutPersistingIt();
    void testingDisablesButtonThenReportsSuccessAndResetsWhenEdited();
    void reportsSafeOfflineFailures_data();
    void reportsSafeOfflineFailures();
    void languageSwitchRetranslatesWithoutLosingDraftIdsOrStatus();
    void stagedKeyUsesDialogBeforeSaveAndSupportsCancel();
    void invalidInputAndStorageFailureKeepTheDraft();
    void endpointAndLanguageChangesGuardDraftKey();
    void credentialDoesNotReachProjectOrExport();
    void largeTextKeepsFieldsAndActionsReachable();

private:
    QTemporaryDir m_settingsDirectory;
};

void AiSettingsDialogTest::initTestCase()
{
    QVERIFY(m_settingsDirectory.isValid());
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("QtBlueprintGeneratorTests"));
    QCoreApplication::setApplicationName(QStringLiteral("AiSettingsDialogTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,
                       QSettings::UserScope,
                       m_settingsDirectory.path());
}

void AiSettingsDialogTest::init()
{
    QSettings().clear();
    qunsetenv("BLUEPRINT_AI_API_KEY");
}

void AiSettingsDialogTest::cleanupTestCase()
{
    QSettings().clear();
    qunsetenv("BLUEPRINT_AI_API_KEY");
}

void AiSettingsDialogTest::mainWindowProvidesModalAiSettingsAction()
{
    MainWindow window;
    window.show();
    auto *menu = requiredChild<QMenu>(&window, "aiMenu");
    auto *action = requiredChild<QAction>(&window, "aiSettingsAction");
    QCOMPARE(menu->title(), QStringLiteral("AI"));
    QCOMPARE(action->text(), QStringLiteral("AI Settings..."));

    bool inspected = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QCOMPARE(dialog->objectName(), QStringLiteral("aiSettingsDialog"));
        inspected = true;
        dialog->reject();
    });
    action->trigger();
    QVERIFY(inspected);
}

void AiSettingsDialogTest::showsSecureDefaultsAndEnvironmentStatus()
{
    {
        MemoryCredentialStore store;
        AiSettingsDialog fresh({}, store);
        fresh.show();
        QCoreApplication::processEvents();
        auto *source = requiredChild<QComboBox>(&fresh, "aiApiKeySourceCombo");
#ifdef Q_OS_WIN
        QCOMPARE(source->currentData().toString(), QStringLiteral("windows"));
#else
        QCOMPARE(source->currentData().toString(), QStringLiteral("session"));
#endif
        auto *key = requiredChild<QLineEdit>(&fresh, "aiApiKeyEdit");
        QVERIFY(key->isVisible());
        QCOMPARE(fresh.focusWidget(), key);
        QVERIFY(key->text().isEmpty());
        QCOMPARE(key->echoMode(), QLineEdit::Password);
        QVERIFY(settingsSnapshot().isEmpty());
    }
    {
        QSettings().setValue("ai/credentialSource", "environment");
        AiSettingsDialog withoutCredential;
        QCOMPARE(requiredChild<QLabel>(&withoutCredential, "aiApiKeyStatusLabel")->text(),
                 QStringLiteral("Not available"));
    }
    QSettings().clear();
    const QByteArray secret("must-never-appear-in-the-dialog");
    qputenv("BLUEPRINT_AI_API_KEY", secret);
    AiSettingsDialog dialog;

    QCOMPARE(dialog.objectName(), QStringLiteral("aiSettingsDialog"));
    auto *provider = requiredChild<QComboBox>(&dialog, "aiProviderCombo");
    auto *endpoint = requiredChild<QLineEdit>(&dialog, "aiEndpointEdit");
    auto *model = requiredChild<QLineEdit>(&dialog, "aiModelEdit");
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    auto *keyStatus = requiredChild<QLabel>(&dialog, "aiApiKeyStatusLabel");
    auto *testButton = requiredChild<QPushButton>(&dialog, "aiTestConnectionButton");
    auto *connectionStatus = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");
    auto *save = requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton");
    auto *cancel = requiredChild<QPushButton>(&dialog, "aiSettingsCancelButton");

    QCOMPARE(provider->count(), 1);
    QCOMPARE(provider->currentData().toString(), QStringLiteral("openai-compatible"));
    QCOMPARE(provider->currentText(), QStringLiteral("OpenAI Compatible"));
    QCOMPARE(endpoint->text(), QStringLiteral("https://api.deepseek.com/chat/completions"));
    QCOMPARE(model->text(), QStringLiteral("deepseek-flash"));
    QCOMPARE(source->count(), 3);
    QCOMPARE(source->currentData().toString(), QStringLiteral("environment"));
    QCOMPARE(source->currentText(), QStringLiteral("Environment variable BLUEPRINT_AI_API_KEY"));
    QCOMPARE(keyStatus->text(), QStringLiteral("Available"));
    QCOMPARE(connectionStatus->text(), QStringLiteral("Not tested"));
    QCOMPARE(testButton->text(), QStringLiteral("Test Connection"));
    QCOMPARE(save->text(), QStringLiteral("Save"));
    QCOMPARE(cancel->text(), QStringLiteral("Cancel"));
    QCOMPARE(dialog.findChildren<QLineEdit *>().size(), 3);
    QVERIFY(requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit")->text().isEmpty());
    const QString allVisible = visibleTexts(dialog).join(QLatin1Char('\n'));
    QVERIFY(!allVisible.contains(QString::fromUtf8(secret)));
}

void AiSettingsDialogTest::savesValidDraftAndReopensIt()
{
    QSettings().setValue("ai/credentialSource", "environment");
    AiSettingsDialog dialog;
    auto *endpoint = requiredChild<QLineEdit>(&dialog, "aiEndpointEdit");
    auto *model = requiredChild<QLineEdit>(&dialog, "aiModelEdit");
    endpoint->setText(QStringLiteral("https://provider.example/v1/chat/completions"));
    model->setText(QStringLiteral("model-one"));

    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton"),
                      Qt::LeftButton);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QSettings stored;
    QCOMPARE(stored.value(QStringLiteral("ai/providerId")).toString(),
             QStringLiteral("openai-compatible"));
    QCOMPARE(stored.value(QStringLiteral("ai/endpoint")).toString(), endpoint->text());
    QCOMPARE(stored.value(QStringLiteral("ai/model")).toString(), model->text());
    QCOMPARE(stored.value(QStringLiteral("ai/credentialSource")).toString(),
             QStringLiteral("environment"));
    QVERIFY(!stored.contains(QStringLiteral("ai/apiKey")));

    AiSettingsDialog reopened;
    QCOMPARE(requiredChild<QLineEdit>(&reopened, "aiEndpointEdit")->text(), endpoint->text());
    QCOMPARE(requiredChild<QLineEdit>(&reopened, "aiModelEdit")->text(), model->text());
}

void AiSettingsDialogTest::cancelDoesNotPersistDraft()
{
    QSettings before;
    before.setValue(QStringLiteral("unrelated/keep"), QStringLiteral("yes"));
    before.sync();
    AiSettingsDialog dialog;
    requiredChild<QLineEdit>(&dialog, "aiEndpointEdit")
        ->setText(QStringLiteral("https://cancelled.example/v1/chat/completions"));
    requiredChild<QLineEdit>(&dialog, "aiModelEdit")->setText(QStringLiteral("cancelled-model"));

    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiSettingsCancelButton"),
                      Qt::LeftButton);

    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    QSettings after;
    QCOMPARE(after.allKeys(), QStringList({QStringLiteral("unrelated/keep")}));
    QCOMPARE(after.value(QStringLiteral("unrelated/keep")).toString(), QStringLiteral("yes"));
}

void AiSettingsDialogTest::invalidDraftDoesNotCreateClientOrPersist()
{
    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory());
    requiredChild<QLineEdit>(&dialog, "aiEndpointEdit")
        ->setText(QStringLiteral("http://insecure.example/chat/completions"));

    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton"),
                      Qt::LeftButton);

    QCOMPARE(probe.calls, 0);
    QCOMPARE(requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel")->text(),
             QStringLiteral("Invalid configuration"));
    QVERIFY(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton")->isEnabled());
    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton"),
                      Qt::LeftButton);
    QCOMPARE(dialog.result(), 0);
    QVERIFY(QSettings().allKeys().isEmpty());
}

void AiSettingsDialogTest::connectionTestUsesUnsavedDraftWithoutPersistingIt()
{
    AiProviderSettings persistedA;
    persistedA.endpoint = QUrl(QStringLiteral("https://stored-a.example/v1/chat/completions"));
    persistedA.model = QStringLiteral("stored-model-a");
    QSettings persistentSettings;
    QString saveError;
    QVERIFY2(persistedA.save(persistentSettings, &saveError), qPrintable(saveError));
    persistentSettings.sync();
    const QMap<QString, QVariant> before = settingsSnapshot();
    QCOMPARE(before.size(), 4);
    QCOMPARE(before.value(QStringLiteral("ai/endpoint")).toString(),
             persistedA.endpoint.toString(QUrl::FullyEncoded));
    QCOMPARE(before.value(QStringLiteral("ai/model")).toString(), persistedA.model);

    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory());
    const QUrl draftEndpointB(QStringLiteral("https://unsaved-b.example/chat/completions"));
    const QString draftModelB = QStringLiteral("unsaved-model-b");
    requiredChild<QLineEdit>(&dialog, "aiEndpointEdit")
        ->setText(draftEndpointB.toString(QUrl::FullyEncoded));
    requiredChild<QLineEdit>(&dialog, "aiModelEdit")->setText(draftModelB);
    QCOMPARE(settingsSnapshot(), before);

    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton"),
                      Qt::LeftButton);

    QCOMPARE(probe.calls, 1);
    QCOMPARE(probe.settings.providerId, QStringLiteral("openai-compatible"));
    QCOMPARE(probe.settings.endpoint, draftEndpointB);
    QCOMPARE(probe.settings.model, draftModelB);
    QCOMPARE(probe.settings.credentialSource, AiCredentialSource::Environment);
    QTRY_COMPARE_WITH_TIMEOUT(
        requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel")->text(),
        QStringLiteral("Success"),
        500);
    QCOMPARE(settingsSnapshot(), before);
    QCOMPARE(settingsSnapshot().keys(),
             QStringList({QStringLiteral("ai/credentialSource"),
                          QStringLiteral("ai/endpoint"),
                          QStringLiteral("ai/model"),
                          QStringLiteral("ai/providerId")}));
}

void AiSettingsDialogTest::testingDisablesButtonThenReportsSuccessAndResetsWhenEdited()
{
    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory());
    auto *button = requiredChild<QPushButton>(&dialog, "aiTestConnectionButton");
    auto *status = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");

    QTest::mouseClick(button, Qt::LeftButton);

    QCOMPARE(status->text(), QStringLiteral("Testing"));
    QVERIFY(!button->isEnabled());
    QCOMPARE(probe.calls, 1);
    QCOMPARE(probe.settings.endpoint,
             QUrl(QStringLiteral("https://api.deepseek.com/chat/completions")));
    QCOMPARE(probe.settings.model, QStringLiteral("deepseek-flash"));
    QVERIFY(probe.client);
    QCOMPARE(probe.client->requests().size(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("Success"), 500);
    QVERIFY(button->isEnabled());

    requiredChild<QLineEdit>(&dialog, "aiModelEdit")->setText(QStringLiteral("changed-model"));
    QCOMPARE(status->text(), QStringLiteral("Not tested"));
}

void AiSettingsDialogTest::reportsSafeOfflineFailures_data()
{
    QTest::addColumn<AiErrorKind>("kind");
    QTest::addColumn<QString>("expected");

    QTest::newRow("credential") << AiErrorKind::CredentialUnavailable
                                  << QStringLiteral("API key is not available");
    QTest::newRow("network") << AiErrorKind::Network << QStringLiteral("Network error");
    QTest::newRow("timeout") << AiErrorKind::Timeout << QStringLiteral("Request timed out");
    QTest::newRow("authentication") << AiErrorKind::Authentication
                                      << QStringLiteral("Authentication failed. Replace the key for the selected source.");
    QTest::newRow("payment") << AiErrorKind::PaymentRequired
                               << QStringLiteral("Payment required");
    QTest::newRow("endpoint") << AiErrorKind::EndpointNotFound
                                << QStringLiteral("Endpoint not found");
    QTest::newRow("model") << AiErrorKind::ModelNotFound << QStringLiteral("Model not found");
    QTest::newRow("rate-limit") << AiErrorKind::RateLimited
                                  << QStringLiteral("Rate limit reached");
    QTest::newRow("response") << AiErrorKind::InvalidResponse
                                << QStringLiteral("Invalid response");
    QTest::newRow("provider") << AiErrorKind::ProviderUnavailable
                                << QStringLiteral("Provider unavailable");
    QTest::newRow("unknown") << AiErrorKind::Unknown << QStringLiteral("Connection failed");
}

void AiSettingsDialogTest::reportsSafeOfflineFailures()
{
    QFETCH(AiErrorKind, kind);
    QFETCH(QString, expected);
    FactoryProbe probe;
    probe.succeed = false;
    probe.result = {kind, 418, QStringLiteral("secret-provider-message")};
    AiSettingsDialog dialog(probe.factory());
    auto *status = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");

    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton"),
                      Qt::LeftButton);

    QTRY_COMPARE_WITH_TIMEOUT(status->text(), expected, 500);
    QVERIFY(!status->text().contains(QStringLiteral("secret-provider-message")));
    QVERIFY(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton")->isEnabled());
}

void AiSettingsDialogTest::languageSwitchRetranslatesWithoutLosingDraftIdsOrStatus()
{
    QSettings().setValue("ai/credentialSource", "environment");
    MainWindow window;
    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory(), &window);
    dialog.show();
    QApplication::processEvents();
    auto *provider = requiredChild<QComboBox>(&dialog, "aiProviderCombo");
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    auto *endpoint = requiredChild<QLineEdit>(&dialog, "aiEndpointEdit");
    auto *model = requiredChild<QLineEdit>(&dialog, "aiModelEdit");
    auto *status = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");
    endpoint->setText(QStringLiteral("https://draft.example/v1/chat/completions"));
    model->setText(QStringLiteral("draft-model"));
    QTest::mouseClick(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton"),
                      Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("Success"), 500);

    QVERIFY(window.setLanguage(QStringLiteral("zh_CN")));
    QApplication::processEvents();

    QCOMPARE(dialog.windowTitle(), QStringLiteral("AI 设置"));
    QCOMPARE(provider->currentText(), QStringLiteral("OpenAI 兼容接口"));
    QCOMPARE(provider->currentData().toString(), QStringLiteral("openai-compatible"));
    QCOMPARE(source->currentText(), QStringLiteral("环境变量 BLUEPRINT_AI_API_KEY"));
    QCOMPARE(source->currentData().toString(), QStringLiteral("environment"));
    QCOMPARE(endpoint->text(), QStringLiteral("https://draft.example/v1/chat/completions"));
    QCOMPARE(model->text(), QStringLiteral("draft-model"));
    QCOMPARE(status->text(), QStringLiteral("成功"));
    QCOMPARE(requiredChild<QPushButton>(&dialog, "aiTestConnectionButton")->text(),
             QStringLiteral("测试连接"));
    QCOMPARE(requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton")->text(),
             QStringLiteral("保存"));
    QCOMPARE(requiredChild<QPushButton>(&dialog, "aiSettingsCancelButton")->text(),
             QStringLiteral("取消"));
    QCOMPARE(requiredChild<QMenu>(&window, "aiMenu")->title(), QStringLiteral("AI"));
    QCOMPARE(requiredChild<QAction>(&window, "aiSettingsAction")->text(),
             QStringLiteral("AI 设置..."));

    QVERIFY(window.setLanguage(QStringLiteral("en")));
}

void AiSettingsDialogTest::stagedKeyUsesDialogBeforeSaveAndSupportsCancel()
{
    MemoryCredentialStore store;
    StubNetworkAccessManager manager;
    auto factory = [&](const AiProviderSettings &provider, QObject *owner) {
        return new OpenAiCompatibleClient(provider.endpoint, provider.model, &manager,
                                          std::chrono::milliseconds(100), owner);
    };
    const auto windows = AiCredentialSource::WindowsCredential;
    const auto url = AiProviderSettings().endpoint;
    AiSettingsDialog dialog(factory, store);
    dialog.show();
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("windows"));
    auto *key = requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit");
    auto *test = requiredChild<QPushButton>(&dialog, "aiTestConnectionButton");
    auto *status = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");
    key->setText("  probe-key\r\n");
    manager.enqueueResponse({providerEnvelope("ok")});
    test->click();
    QTRY_COMPARE(status->text(), QStringLiteral("Success"));
    QCOMPARE(manager.requests.size(), 1);
    QCOMPARE(manager.requests.front().rawHeader("Authorization"), QByteArray("Bearer probe-key"));
    QVERIFY(settingsSnapshot().isEmpty());
    QCOMPARE(store.writes, 0);
    QTest::keyClick(key, Qt::Key_Return);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(key->text().isEmpty());
    QCOMPARE(store.key(windows, url), QByteArray("probe-key"));
    const auto snapshot = settingsSnapshot();
    QCOMPARE(snapshot.size(), 4);

    qputenv("BLUEPRINT_AI_API_KEY", "unrelated-env-key");
    AiSettingsDialog edit(factory, store);
    edit.show();
    key = requiredChild<QLineEdit>(&edit, "aiApiKeyEdit");
    QVERIFY(key->text().isEmpty());
    QVERIFY(!visibleTexts(edit).join(' ').contains("probe-key"));
    auto *saved = requiredChild<QLabel>(&edit, "aiApiKeyStatusLabel");
    QVERIFY(saved->text().contains(url.host()));
    auto *endpoint = requiredChild<QLineEdit>(&edit, "aiEndpointEdit");
    key->setText("discarded-draft");
    endpoint->setText("https://other.example/chat/completions");
    QVERIFY(key->text().isEmpty());
    QVERIFY(saved->text().contains("cleared the unsaved key"));
    QVERIFY(saved->text().contains(url.host()));
    QVERIFY(!visibleTexts(edit).join(' ').contains("discarded-draft"));
    endpoint->setText(url.toString());
    test = requiredChild<QPushButton>(&edit, "aiTestConnectionButton");
    status = requiredChild<QLabel>(&edit, "aiConnectionStatusLabel");
    key->setText("replacement-key");
    for (int code : {401, 403}) {
        manager.enqueueResponse({"private provider response: replacement-key", code});
        test->click();
        QTRY_VERIFY(status->text().contains("Replace the key"));
        QVERIFY(!visibleTexts(edit).join(' ').contains("replacement-key"));
        QVERIFY(!visibleTexts(edit).join(' ').contains("private provider"));
        QCOMPARE(manager.requests.last().rawHeader("Authorization"), QByteArray("Bearer replacement-key"));
    }
    manager.enqueueResponse({{}, 200, QNetworkReply::NoError, false});
    test->click();
    QTRY_COMPARE(status->text(), QStringLiteral("Request timed out"));
    QCOMPARE(store.key(windows, url), QByteArray("probe-key"));
    QCOMPARE(key->text(), QStringLiteral("replacement-key"));
    QVERIFY(test->isEnabled());

    auto *clear = requiredChild<QPushButton>(&edit, "aiClearApiKeyButton");
    clear->click();
    const auto before = manager.requests.size();
    test->click();
    QTRY_COMPARE(status->text(), QStringLiteral("API key is not available"));
    QCOMPARE(manager.requests.size(), before);
    QCOMPARE(store.key(windows, url), QByteArray("probe-key"));
    QTest::keyClick(key, Qt::Key_Escape);
    QCOMPARE(edit.result(), int(QDialog::Rejected));
    QVERIFY(key->text().isEmpty());
    QCOMPARE(settingsSnapshot(), snapshot);
    QCOMPARE(store.key(windows, url), QByteArray("probe-key"));

    AiSettingsDialog finalEdit(factory, store);
    source = requiredChild<QComboBox>(&finalEdit, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("session"));
    QVERIFY(requiredChild<QLabel>(&finalEdit, "aiApiKeyStatusLabel")->text().contains("still saved"));
    source->setCurrentIndex(source->findData("windows"));
    clear = requiredChild<QPushButton>(&finalEdit, "aiClearApiKeyButton");
    clear->click();
    clear->click();
    manager.enqueueResponse({providerEnvelope("ok")});
    requiredChild<QPushButton>(&finalEdit, "aiTestConnectionButton")->click();
    QTRY_COMPARE(manager.requests.size(), before + 1);
    QCOMPARE(manager.requests.last().rawHeader("Authorization"), QByteArray("Bearer probe-key"));
    clear->click();
    requiredChild<QPushButton>(&finalEdit, "aiSettingsSaveButton")->click();
    QCOMPARE(finalEdit.result(), int(QDialog::Accepted));
    QVERIFY(store.key(windows, url).isEmpty());
    QCOMPARE(settingsSnapshot(), snapshot);
    AiSettingsDialog cleared(factory, store);
    requiredChild<QPushButton>(&cleared, "aiTestConnectionButton")->click();
    QTRY_COMPARE(requiredChild<QLabel>(&cleared, "aiConnectionStatusLabel")->text(),
                 QStringLiteral("API key is not available"));
    QCOMPARE(manager.requests.size(), before + 1);
}

void AiSettingsDialogTest::invalidInputAndStorageFailureKeepTheDraft()
{
    MemoryCredentialStore store;
    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory(), store);
    dialog.show();
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("windows"));
    auto *key = requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit");
    auto *status = requiredChild<QLabel>(&dialog, "aiConnectionStatusLabel");
    auto *save = requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton");
    for (const auto &bad : {QStringLiteral("internal space"), QStringLiteral("in\nvalid"),
                            QStringLiteral("密钥"), QString(2049, 'x')}) {
        key->setText(bad);
        requiredChild<QPushButton>(&dialog, "aiTestConnectionButton")->click();
        save->click();
        QCOMPARE(probe.calls, 0);
        QCOMPARE(key->text(), bad);
        QVERIFY(status->text().contains("2048"));
        QVERIFY(dialog.isVisible());
        QCOMPARE(store.writes, 0);
    }
    key->setText("session-draft");
    store.writeError = 1312;
    save->click();
    QVERIFY(dialog.isVisible());
    QVERIFY(settingsSnapshot().isEmpty());
    QVERIFY(status->text().contains("1312"));
    QVERIFY(status->text().contains("Session only"));
    source->setCurrentIndex(source->findData("session"));
    QCOMPARE(key->text(), "session-draft");
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(AiProviderSettings::load(QSettings{}).credentialSource, AiCredentialSource::Session);
    QCOMPARE(store.key(AiCredentialSource::Session, AiProviderSettings().endpoint), QByteArray("session-draft"));
    QVERIFY(!store.status(AiCredentialSource::WindowsCredential).present);
    QVERIFY(qEnvironmentVariableIsEmpty("BLUEPRINT_AI_API_KEY"));

    store.readError = 1312;
    AiSettingsDialog offline(probe.factory(), store);
    source = requiredChild<QComboBox>(&offline, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("windows"));
    QVERIFY(requiredChild<QLabel>(&offline, "aiApiKeyStatusLabel")->text().contains("1312"));
    auto *retry = requiredChild<QLineEdit>(&offline, "aiApiKeyEdit");
    retry->setText("new-entry");
    source->setCurrentIndex(source->findData("session"));
    QCOMPARE(retry->text(), QStringLiteral("new-entry"));
    offline.reject();
    QVERIFY(retry->text().isEmpty());
}

void AiSettingsDialogTest::endpointAndLanguageChangesGuardDraftKey()
{
    MainWindow window;
    MemoryCredentialStore store;
    FactoryProbe probe;
    AiSettingsDialog dialog(probe.factory(), store, &window);
    dialog.show();
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("session"));
    auto *key = requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit");
    key->setText("language-draft");
    QVERIFY(window.setLanguage("zh_CN"));
    QTRY_COMPARE(source->currentText(), QStringLiteral("仅本次会话"));
    QCOMPARE(key->text(), QStringLiteral("language-draft"));
    QCOMPARE(requiredChild<QPushButton>(&dialog, "aiClearApiKeyButton")->text(), QStringLiteral("清除密钥"));
    QVERIFY(requiredChild<QLabel>(&dialog, "aiSourceHelp")->text().contains("内存"));
    QVERIFY(window.setLanguage("en"));
    QTRY_COMPARE(source->currentText(), QStringLiteral("Session only"));
    QCOMPARE(key->text(), QStringLiteral("language-draft"));
    auto *endpoint = requiredChild<QLineEdit>(&dialog, "aiEndpointEdit");
    endpoint->setText("https://api.deepseek.com:443/same-origin");
    QCOMPARE(key->text(), QStringLiteral("language-draft"));
    auto *status = requiredChild<QLabel>(&dialog, "aiApiKeyStatusLabel");
    QCOMPARE(status->text(), QStringLiteral("Test uses the new key. Save to apply it."));
    endpoint->setText("https://new.example:443/new-origin");
    QVERIFY(key->text().isEmpty());
    const auto hint = QStringLiteral("The server changed. Paste the key again.");
    QCOMPARE(status->text(), hint);
    endpoint->setText("https://new.example:443/new-origin/v1");
    QCOMPARE(status->text(), hint);
    QVERIFY(window.setLanguage("zh_CN"));
    QTRY_COMPARE(status->text(), QStringLiteral("服务器已更改，请重新粘贴密钥。"));
    QVERIFY(!visibleTexts(dialog).join(' ').contains("language-draft"));
    QVERIFY(window.setLanguage("en"));
    QTRY_COMPARE(status->text(), hint);
    key->setText("replacement-draft");
    QCOMPARE(status->text(), QStringLiteral("Test uses the new key. Save to apply it."));
    endpoint->setText("https://new.example:8443/new-origin/v1");
    QVERIFY(key->text().isEmpty());
    QCOMPARE(status->text(), hint);
    source->setCurrentIndex(source->findData("windows"));
    QCOMPARE(status->text(), QStringLiteral("No key entered."));
    source->setCurrentIndex(source->findData("session"));
    QCOMPARE(status->text(), QStringLiteral("No key entered."));
    QCOMPARE(probe.calls, 0);
    QCOMPARE(store.writes, 0);
}

void AiSettingsDialogTest::credentialDoesNotReachProjectOrExport()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString project = root.filePath("project");
    const QString workspace = root.filePath("workspace");
    const QString exported = root.filePath("export");
    for (const auto &directory : {project, workspace, exported}) QVERIFY(QDir().mkpath(directory));
    const QString fixture = QString::fromUtf8(AI_SETTINGS_FIXTURE_DIR);
    const QString blueprint = project + "/blueprint.json";
    QVERIFY(QFile::copy(fixture + "/blueprint.json", blueprint));
    QFile source(blueprint);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QString error;
    const auto document = BlueprintSerializer::fromJson(source.readAll(), &error);
    QVERIFY2(document.has_value(), qPrintable(error));
    source.close();
    QVERIFY2(ProjectScaffolder::create(*document, workspace, &error), qPrintable(error));
    QFile examples(fixture + "/fake-ai-response.json");
    QVERIFY(examples.open(QIODevice::ReadOnly));
    const auto responses = QJsonDocument::fromJson(examples.readAll()).array();
    QVERIFY(!responses.isEmpty());

    const auto key = "only-in-header-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QByteArray utf8 = key.toUtf8();
    QByteArray utf16le;
    for (char ch : utf8) {
        utf16le.append(ch);
        utf16le.append(char(0));
    }
    const auto clean = [&](const QByteArray &bytes) {
        return !bytes.contains(utf8) && !bytes.contains(utf16le);
    };

    MemoryCredentialStore store;
    AiSettingsDialog dialog({}, store);
    auto *sourceCombo = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    sourceCombo->setCurrentIndex(sourceCombo->findData("windows"));
    requiredChild<QLineEdit>(&dialog, "aiEndpointEdit")->setText("https://mock.invalid/v1/chat");
    requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit")->setText(key);
    requiredChild<QPushButton>(&dialog, "aiSettingsSaveButton")->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    const auto provider = AiProviderSettings::load(QSettings{});
    QCOMPARE(provider.credentialSource, AiCredentialSource::WindowsCredential);
    QVERIFY(clean(QProcessEnvironment::systemEnvironment().toStringList().join(' ').toUtf8()));
    StubNetworkAccessManager manager;
    OpenAiCompatibleClient client(provider.endpoint, provider.model, &manager);
    client.setCredentialSource(provider.credentialSource, store);
    GenerationService service(&client);
    QSignalSpy success(&service, &GenerationService::generationSucceeded);
    QSignalSpy failure(&service, &GenerationService::generationFailed);
    for (const auto &response : responses) {
        const QString node = response.toObject().value("nodeId").toString();
        const QString batch = "mock-" + node;
        manager.enqueueResponse({providerEnvelope(QJsonDocument(response.toObject()).toJson())});
        const QString prompt = "Implement " + node;
        QVERIFY(!service.generate(prompt, node, workspace + "/candidates/" + batch + '/' + node).isNull());
        QTRY_COMPARE(success.size(), 1);
        QCOMPARE(failure.size(), 0);
        QVERIFY(manager.requests.last().rawHeader("Authorization") == "Bearer " + utf8);
        QVERIFY(clean(manager.requestBodies.last()));
        const auto result = qvariant_cast<GenerationResult>(success.takeFirst().at(1));
        QVERIFY2(GenerationService::persistCandidate(workspace, batch, result, provider.model, prompt, &error),
                 qPrintable(error));
        for (const auto &file : result.files) {
            const auto preview = GenerationService::previewCandidate(workspace, batch, node, file.relativePath, &error);
            QVERIFY2(preview.has_value(), qPrintable(error));
            QVERIFY2(GenerationService::acceptCandidate(workspace, *preview, false, std::nullopt, &error),
                     qPrintable(error));
        }
    }
    QCOMPARE(manager.requests.size(), responses.size());
    QVERIFY2(ProjectExporter::exportProject(workspace, exported, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(exported + "/blueprint.json"));

    BlueprintV2LayoutStore layoutStore;
    BlueprintV2Layout layout;
    bool found = false;
    const QString layoutPath = BlueprintV2LayoutStore::pathForBlueprint(blueprint);
    const auto cleanup = qScopeGuard([&] { QFile::remove(layoutPath); });
    QVERIFY2(layoutStore.open(blueprint, layout, found, error), qPrintable(error));
    layout.positions.insert("login_page", QPointF(10, 20));
    QVERIFY2(layoutStore.save(layout, error), qPrintable(error));
    QStringList paths{layoutPath};
    for (const auto &directory : {root.path(), m_settingsDirectory.path()}) {
        QDirIterator files(directory, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (files.hasNext()) paths.append(files.next());
    }
    QVERIFY(paths.contains(QSettings().fileName()));
    for (const auto &path : paths) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY2(clean(file.readAll()), "API key found outside the credential store");
    }
}

void AiSettingsDialogTest::largeTextKeepsFieldsAndActionsReachable()
{
    MemoryCredentialStore store;
    store.readError = 1312;
    AiSettingsDialog dialog({}, store);
    auto *source = requiredChild<QComboBox>(&dialog, "aiApiKeySourceCombo");
    source->setCurrentIndex(source->findData("windows"));
    auto font = dialog.font();
    font.setPixelSize(20);
    dialog.setFont(font);
    dialog.resize(480, 300);
    dialog.show();
    QCoreApplication::processEvents();
    auto *scroll = requiredChild<QScrollArea>(&dialog, "aiSettingsScroll");
    auto *key = requiredChild<QLineEdit>(&dialog, "aiApiKeyEdit");
    auto *status = requiredChild<QLabel>(&dialog, "aiApiKeyStatusLabel");
    QVERIFY(scroll->verticalScrollBar()->maximum() > 0);
    QVERIFY(key->height() >= key->fontMetrics().height());
    QVERIFY(status->height() >= status->heightForWidth(status->width()));
    scroll->ensureWidgetVisible(status);
    for (const auto *name : {"aiSettingsSaveButton", "aiSettingsCancelButton"}) {
        auto *button = requiredChild<QPushButton>(&dialog, name);
        QVERIFY(button->isVisibleTo(&dialog));
        QVERIFY(dialog.rect().contains(button->mapTo(&dialog, button->rect().center())));
    }
}

QTEST_MAIN(AiSettingsDialogTest)

#include "tst_ai_settings_dialog.moc"
