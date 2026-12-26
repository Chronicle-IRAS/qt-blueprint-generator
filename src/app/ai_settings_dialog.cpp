#include "app/ai_settings_dialog.h"

#include "ai/ai_connection_tester.h"
#include "ai/openai_compatible_client.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include "ui/theme.h"
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QVBoxLayout>

#include <utility>

namespace {

AiSettingsDialog::ClientFactory productionClientFactory()
{
    return [](const AiProviderSettings &settings, QObject *parent) {
        return new OpenAiCompatibleClient(settings.endpoint, settings.model, parent);
    };
}

void setFormLabel(QFormLayout *form, QWidget *field, const QString &text)
{
    if (auto *label = qobject_cast<QLabel *>(form->labelForField(field))) {
        label->setText(text);
    }
}

} // namespace

AiSettingsDialog::AiSettingsDialog(QWidget *parent)
    : AiSettingsDialog(productionClientFactory(), parent)
{
}

AiSettingsDialog::AiSettingsDialog(ClientFactory clientFactory, QWidget *parent)
    : AiSettingsDialog(std::move(clientFactory), AiCredentialStore::instance(), parent)
{
}

AiSettingsDialog::AiSettingsDialog(ClientFactory clientFactory, AiCredentialStore &credentials,
                                   QWidget *parent)
    : QDialog(parent)
    , m_clientFactory(std::move(clientFactory))
    , m_credentials(credentials)
    , m_windows(credentials.status(AiCredentialSource::WindowsCredential))
{
    setObjectName(QStringLiteral("aiSettingsDialog"));
    setModal(true);
    const int line = fontMetrics().height();
    const QSize preferred(qMax(660, line * 27 + 160), qMax(374, line * 17 + 108));
    const auto available = screen()->availableGeometry().size() - QSize(48, 80);
    resize(preferred.boundedTo(available));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(EditorTheme::SpaceLarge, EditorTheme::SpaceLarge,
                               EditorTheme::SpaceLarge, EditorTheme::SpaceLarge);
    layout->setSpacing(EditorTheme::SpaceMedium);
    // Keep Save and Cancel reachable on small screens. The form can grow
    // with translated labels, multi-line errors, text scaling and DPI.
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("aiSettingsScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setFocusPolicy(Qt::NoFocus);
    auto *body = new QWidget;
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(EditorTheme::SpaceMedium);
    m_form = new QFormLayout;
    m_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_form->setSpacing(EditorTheme::SpaceMedium);

    m_providerCombo = new QComboBox(body);
    m_providerCombo->setObjectName(QStringLiteral("aiProviderCombo"));
    m_providerCombo->addItem(QString(), QStringLiteral("openai-compatible"));
    m_form->addRow(new QLabel(body), m_providerCombo);

    m_endpointEdit = new QLineEdit(body);
    m_endpointEdit->setObjectName(QStringLiteral("aiEndpointEdit"));
    m_form->addRow(new QLabel(body), m_endpointEdit);

    m_modelEdit = new QLineEdit(body);
    m_modelEdit->setObjectName(QStringLiteral("aiModelEdit"));
    m_form->addRow(new QLabel(body), m_modelEdit);

    m_apiKeySourceCombo = new QComboBox(body);
    m_apiKeySourceCombo->setObjectName(QStringLiteral("aiApiKeySourceCombo"));
    m_apiKeySourceCombo->addItem(QString(), QStringLiteral("environment"));
    m_apiKeySourceCombo->addItem(QString(), QStringLiteral("windows"));
    m_apiKeySourceCombo->addItem(QString(), QStringLiteral("session"));
    m_form->addRow(new QLabel(body), m_apiKeySourceCombo);

    m_keyRow = new QWidget(body);
    auto *keyLayout = new QHBoxLayout(m_keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    m_apiKeyEdit = new QLineEdit(m_keyRow);
    m_apiKeyEdit->setObjectName(QStringLiteral("aiApiKeyEdit"));
    m_apiKeyEdit->setEchoMode(QLineEdit::Password);
    m_apiKeyEdit->setDragEnabled(false);
    m_clearKeyButton = new QPushButton(m_keyRow);
    m_clearKeyButton->setObjectName(QStringLiteral("aiClearApiKeyButton"));
    m_clearKeyButton->setAutoDefault(false);
    keyLayout->addWidget(m_apiKeyEdit, 1);
    keyLayout->addWidget(m_clearKeyButton);
    m_keyRow->setFocusProxy(m_apiKeyEdit);
    m_form->addRow(new QLabel(body), m_keyRow);

    m_apiKeyStatusLabel = new QLabel(body);
    m_apiKeyStatusLabel->setWordWrap(true);
    m_apiKeyStatusLabel->setTextFormat(Qt::PlainText);
    m_apiKeyStatusLabel->setObjectName(QStringLiteral("aiApiKeyStatusLabel"));
    m_form->addRow(new QLabel(body), m_apiKeyStatusLabel);

    auto *connectionWidget = new QWidget(body);
    auto *connectionLayout = new QHBoxLayout(connectionWidget);
    connectionLayout->setContentsMargins(0, 0, 0, 0);
    m_testConnectionButton = new QPushButton(connectionWidget);
    m_testConnectionButton->setAutoDefault(false);
    m_testConnectionButton->setObjectName(QStringLiteral("aiTestConnectionButton"));
    m_connectionStatusLabel = new QLabel(connectionWidget);
    m_connectionStatusLabel->setWordWrap(true);
    m_connectionStatusLabel->setObjectName(QStringLiteral("aiConnectionStatusLabel"));
    connectionLayout->addWidget(m_testConnectionButton);
    connectionLayout->addWidget(m_connectionStatusLabel, 1);
    m_form->addRow(new QLabel(body), connectionWidget);
    bodyLayout->addLayout(m_form);
    m_sourceHelp = new QLabel(body);
    m_sourceHelp->setObjectName(QStringLiteral("aiSourceHelp"));
    m_sourceHelp->setWordWrap(true);
    bodyLayout->addWidget(m_sourceHelp);
    bodyLayout->addStretch();
    scroll->setWidget(body);
    body->setAutoFillBackground(false);
    scroll->viewport()->setAutoFillBackground(false);
    layout->addWidget(scroll, 1);

    auto *buttons = new QDialogButtonBox(this);
    m_saveButton = new QPushButton;
    m_saveButton->setObjectName(QStringLiteral("aiSettingsSaveButton"));
    m_saveButton->setProperty("role", "primary");
    m_saveButton->setDefault(true);
    buttons->addButton(m_saveButton, QDialogButtonBox::AcceptRole);
    m_cancelButton = buttons->addButton(QString(), QDialogButtonBox::RejectRole);
    m_cancelButton->setObjectName(QStringLiteral("aiSettingsCancelButton"));
    layout->addWidget(buttons);

    QSettings settings;
    const AiProviderSettings stored = AiProviderSettings::load(settings);
    const int providerIndex = m_providerCombo->findData(stored.providerId);
    m_providerCombo->setCurrentIndex(providerIndex >= 0 ? providerIndex : 0);
    m_endpointEdit->setText(stored.endpoint.toString(QUrl::FullyEncoded));
    m_modelEdit->setText(stored.model);
    QString credentialId = stored.credentialSourceId();
    if (!settings.contains(QStringLiteral("ai/credentialSource"))
        && qEnvironmentVariableIsEmpty("BLUEPRINT_AI_API_KEY")) {
#ifdef Q_OS_WIN
        credentialId = QStringLiteral("windows");
#else
        credentialId = QStringLiteral("session");
#endif
    }
    // An unknown future source requires explicit selection, never an
    // automatic fallback to an unrelated environment credential.
    m_apiKeySourceCombo->setCurrentIndex(m_apiKeySourceCombo->findData(credentialId));

    connect(m_testConnectionButton,
            &QPushButton::clicked,
            this,
            &AiSettingsDialog::testConnection);
    connect(m_saveButton, &QPushButton::clicked, this, &AiSettingsDialog::saveSettings);
    connect(m_cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::finished, this, [this] {
        // A caller may keep a closed dialog alive. Discard the draft and
        // its undo history immediately, including a cancelled connection test.
        m_clearPending = false;
        m_apiKeyEdit->setText({});
        if (m_draftClearedForServerChange) {
            m_draftClearedForServerChange = false;
            refreshCredentialControls();
        }
        resetConnectionState();
    });
    connect(m_endpointEdit, &QLineEdit::textChanged, this, [this] {
        if (!m_apiKeyEdit->text().isEmpty()
            && m_draftOrigin != AiCredentialStore::origin(formSettings().endpoint)) {
            m_apiKeyEdit->clear();
            m_draftClearedForServerChange = true;
        }
        resetConnectionState();
        refreshCredentialControls();
    });
    connect(m_modelEdit,
            &QLineEdit::textChanged,
            this,
            [this] { resetConnectionState(); });
    connect(m_providerCombo,
            &QComboBox::currentIndexChanged,
            this,
            [this] { resetConnectionState(); });
    connect(m_apiKeySourceCombo, &QComboBox::currentIndexChanged, this, [this] {
        const auto source = formSettings().credentialSource;
        const bool retryInSession = source == AiCredentialSource::Session
                                    && (m_windows.error || m_displayState == DisplayState::StorageFailure);
        m_clearPending = false;
        m_draftClearedForServerChange = false;
        if (!retryInSession) m_apiKeyEdit->clear();
        resetConnectionState();
        refreshCredentialControls();
        if (!m_keyRow->isHidden()) m_apiKeyEdit->setFocus();
    });
    connect(m_apiKeyEdit, &QLineEdit::textChanged, this, [this] {
        m_clearPending = false;
        m_draftClearedForServerChange = false;
        m_draftOrigin = AiCredentialStore::origin(formSettings().endpoint);
        resetConnectionState();
        refreshCredentialControls();
    });
    connect(m_clearKeyButton, &QPushButton::clicked, this, [this] {
        const bool clear = !m_clearPending;
        m_apiKeyEdit->clear();
        m_draftClearedForServerChange = false;
        m_clearPending = clear;
        resetConnectionState();
        refreshCredentialControls();
        m_apiKeyEdit->setFocus();
    });

    retranslateUi();
    if (!m_keyRow->isHidden()) m_apiKeyEdit->setFocus();
}

void AiSettingsDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
    }
}

AiProviderSettings AiSettingsDialog::formSettings() const
{
    AiProviderSettings settings;
    settings.providerId = m_providerCombo->currentData().toString();
    settings.endpoint = QUrl(m_endpointEdit->text());
    settings.model = m_modelEdit->text();
    settings.credentialSource =
        AiProviderSettings::sourceFromId(m_apiKeySourceCombo->currentData().toString());
    return settings;
}

std::optional<QByteArray> AiSettingsDialog::keyEdit() const
{
    if (m_clearPending) return QByteArray{};
    if (m_apiKeyEdit->text().isEmpty()) return std::nullopt;
    return m_apiKeyEdit->text().toUtf8();
}

QString AiSettingsDialog::storageErrorText(unsigned long code) const
{
    return tr("Windows Credential Manager is unavailable (error %1). Choose Session only to continue.")
        .arg(code);
}

void AiSettingsDialog::refreshCredentialControls()
{
    const auto provider = formSettings();
    const auto source = provider.credentialSource;
    const bool windows = source == AiCredentialSource::WindowsCredential;
    const bool session = source == AiCredentialSource::Session;
    const auto state = windows ? m_windows : m_credentials.status(source);
    m_form->setRowVisible(m_keyRow, windows || session);
    m_clearKeyButton->setEnabled(state.present || m_clearPending || !m_apiKeyEdit->text().isEmpty());
    m_clearKeyButton->setText(m_clearPending ? tr("Undo Clear") : tr("Clear Key"));
    m_apiKeyEdit->setPlaceholderText(state.present && !m_clearPending
                                        ? tr("Paste to replace the existing key")
                                        : tr("Paste an API key"));

    QString status;
    if (source == AiCredentialSource::Unknown) {
        status = tr("Select a key source.");
    } else if (state.error) {
        status = storageErrorText(state.error);
    } else if (m_clearPending) {
        status = tr("Save to clear this key. Cancel keeps the existing key.");
    } else if (!m_apiKeyEdit->text().isEmpty()) {
        status = tr("Test uses the new key. Save to apply it.");
    } else if (state.invalid) {
        status = tr("Invalid key. Copy the key again without spaces or line breaks.");
    } else if (source == AiCredentialSource::Environment) {
        status = state.present ? tr("Available") : tr("Not available");
    } else if (!state.present) {
        status = m_draftClearedForServerChange ? tr("The server changed. Paste the key again.")
                                              : tr("No key entered.");
    } else if (state.origin != AiCredentialStore::origin(provider.endpoint)) {
        status = tr("Key belongs to %1. Enter a key for this server.").arg(state.origin);
    } else {
        status = windows ? tr("Saved for %1.").arg(state.origin)
                         : tr("Available for %1 until the editor closes.").arg(state.origin);
    }
    if (m_draftClearedForServerChange && (state.present || state.error || state.invalid))
        status = tr("Changing the server cleared the unsaved key. %1").arg(status);
    if (!windows && m_windows.present)
        status += QStringLiteral(" ") + tr("A Windows key is still saved and will not be used.");
    m_apiKeyStatusLabel->setText(status);

    QString help = tr("Only the selected source is used. Switching sources does not delete saved keys.");
    if (windows) {
        help += QStringLiteral(" ") + tr("Programs under your Windows account can read saved keys. For untrusted projects, clear the Windows key and use Session only.");
    } else if (session) {
        help += QStringLiteral(" ") + tr("The key is kept in memory until you exit the editor.");
    } else if (source == AiCredentialSource::Environment) {
        help += QStringLiteral(" ") + tr("To change the environment variable, restart the editor from the updated environment.");
    }
    m_sourceHelp->setText(help);
}

void AiSettingsDialog::testConnection()
{
    const AiProviderSettings settings = formSettings();
    if (!settings.validate()) {
        setDisplayState(DisplayState::InvalidConfiguration);
        return;
    }

    const auto edit = keyEdit();
    if (edit && !m_clearPending && AiCredentialStore::normalizedKey(*edit).isEmpty()) {
        setDisplayState(DisplayState::InvalidKey);
        return;
    }
    resetConnectionState();
    IAiClient *client = m_clientFactory ? m_clientFactory(settings, this) : nullptr;
    if (auto *compatible = dynamic_cast<OpenAiCompatibleClient *>(client))
        compatible->setCredentialSource(settings.credentialSource, m_credentials, edit);
    m_client = client;
    m_tester = new AiConnectionTester(client, this);
    connect(m_tester,
            &AiConnectionTester::stateChanged,
            this,
            [this](AiConnectionState state, const AiClientError &error) {
                switch (state) {
                case AiConnectionState::Testing:
                    setDisplayState(DisplayState::Testing);
                    break;
                case AiConnectionState::Success:
                    setDisplayState(DisplayState::Success);
                    break;
                case AiConnectionState::Failure:
                    setDisplayState(DisplayState::Failure, error.kind);
                    break;
                }
            });
    m_tester->testConnection();
}

void AiSettingsDialog::saveSettings()
{
    const AiProviderSettings settings = formSettings();
    if (!settings.validate()) {
        setDisplayState(DisplayState::InvalidConfiguration);
        return;
    }

    QSettings persistentSettings;
    const auto result = m_credentials.save(persistentSettings, settings, keyEdit());
    m_storageError = result.error;
    switch (result.failure) {
    case AiCredentialStore::Failure::None:
        accept();
        return;
    case AiCredentialStore::Failure::InvalidKey:
        setDisplayState(DisplayState::InvalidKey);
        break;
    case AiCredentialStore::Failure::Storage:
        setDisplayState(DisplayState::StorageFailure);
        break;
    case AiCredentialStore::Failure::Rollback:
        setDisplayState(DisplayState::RollbackFailure);
        break;
    case AiCredentialStore::Failure::Settings:
        setDisplayState(DisplayState::SaveFailure);
        break;
    }
}

void AiSettingsDialog::resetConnectionState()
{
    delete m_tester;
    m_tester = nullptr;
    delete m_client;
    m_client = nullptr;
    setDisplayState(DisplayState::NotTested);
}

void AiSettingsDialog::setDisplayState(DisplayState state, AiErrorKind errorKind)
{
    m_displayState = state;
    m_errorKind = errorKind;
    m_testConnectionButton->setEnabled(state != DisplayState::Testing);
    m_connectionStatusLabel->setText(connectionStatusText());
}

QString AiSettingsDialog::connectionStatusText() const
{
    switch (m_displayState) {
    case DisplayState::NotTested:
        return tr("Not tested");
    case DisplayState::Testing:
        return tr("Testing");
    case DisplayState::Success:
        return tr("Success");
    case DisplayState::InvalidConfiguration:
        return tr("Invalid configuration");
    case DisplayState::InvalidKey:
        return tr("Use 1 to 2048 printable ASCII characters with no internal spaces. Copy the key again.");
    case DisplayState::StorageFailure:
        return storageErrorText(m_storageError);
    case DisplayState::RollbackFailure:
        return tr("Settings were not saved and the previous key could not be restored (error %1). Check Windows Credential Manager.").arg(m_storageError);
    case DisplayState::SaveFailure:
        return tr("Settings could not be saved");
    case DisplayState::Failure:
        break;
    }

    switch (m_errorKind) {
    case AiErrorKind::InvalidConfiguration:
        return tr("Invalid configuration");
    case AiErrorKind::CredentialUnavailable:
        return tr("API key is not available");
    case AiErrorKind::Network:
        return tr("Network error");
    case AiErrorKind::Timeout:
        return tr("Request timed out");
    case AiErrorKind::Authentication:
        return tr("Authentication failed. Replace the key for the selected source.");
    case AiErrorKind::PaymentRequired:
        return tr("Payment required");
    case AiErrorKind::EndpointNotFound:
        return tr("Endpoint not found");
    case AiErrorKind::ModelNotFound:
        return tr("Model not found");
    case AiErrorKind::RateLimited:
        return tr("Rate limit reached");
    case AiErrorKind::InvalidResponse:
        return tr("Invalid response");
    case AiErrorKind::ProviderUnavailable:
        return tr("Provider unavailable");
    case AiErrorKind::Unknown:
        return tr("Connection failed");
    }
    return tr("Connection failed");
}

void AiSettingsDialog::retranslateUi()
{
    setWindowTitle(tr("AI Settings"));
    m_providerCombo->setItemText(0, tr("OpenAI Compatible"));
    m_apiKeySourceCombo->setItemText(
        0,
        tr("Environment variable BLUEPRINT_AI_API_KEY"));
    m_apiKeySourceCombo->setItemText(1, tr("Save to Windows"));
    m_apiKeySourceCombo->setItemText(2, tr("Session only"));
    m_apiKeyEdit->setAccessibleName(tr("API Key"));
    setFormLabel(m_form, m_keyRow, tr("API Key"));
    refreshCredentialControls();
    m_testConnectionButton->setText(tr("Test Connection"));
    m_connectionStatusLabel->setText(connectionStatusText());
    m_saveButton->setText(tr("Save"));
    m_cancelButton->setText(tr("Cancel"));
    setFormLabel(m_form, m_providerCombo, tr("Provider"));
    setFormLabel(m_form, m_endpointEdit, tr("Chat Completions Endpoint"));
    setFormLabel(m_form, m_modelEdit, tr("Model"));
    setFormLabel(m_form, m_apiKeySourceCombo, tr("API Key Source"));
    setFormLabel(m_form, m_apiKeyStatusLabel, tr("API Key Status"));
    setFormLabel(m_form,
                 m_testConnectionButton->parentWidget(),
                 tr("Connection Status"));
}
