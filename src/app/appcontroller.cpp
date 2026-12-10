#include "app/appcontroller.h"

#include "app/logging.h"
#include "app/singleinstance.h"
#include "core/appinfo.h"
#include "core/languages.h"
#include "core/proofreadingmanager.h"
#include "core/proofreadingservice.h"
#include "core/proofreadingtext.h"
#include "core/settings.h"
#include "core/translationmanager.h"
#include "core/translationservice.h"
#include "core/uilanguages.h"
#include "net/networkmanager.h"
#include "platform/autostart.h"
#include "platform/hotkeymanager.h"
#include "platform/secretprotector.h"
#include "platform/selectiongrabber.h"
#include "platform/windowactivation.h"

#ifdef Q_OS_LINUX
#  include "platform/sessiontype.h"
#endif
#include "services/bingwebservice.h"
#include "services/deeplservice.h"
#include "services/duckduckgoservice.h"
#include "services/googletranslateservice.h"
#include "services/languagetoolservice.h"
#include "services/libretranslateservice.h"
#include "services/llmproofreadingservice.h"
#include "services/mozhiservice.h"
#include "services/mymemoryservice.h"
#include "services/openaicompatibleservice.h"
#include "services/reversoservice.h"
#include "services/yandexwebservice.h"
#include "ui/appicon.h"
#include "ui/mainwindow.h"
#include "ui/popupwindow.h"
#include "ui/proofreadingerrortext.h"
#include "ui/proofreadingpopupwindow.h"
#include "ui/proofreadingwindow.h"
#include "ui/settingsdialog.h"
#include "ui/trayicon.h"
#include "ui/translationerrortext.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QLibraryInfo>
#include <QMessageBox>
#include <QMimeData>
#include <QSessionManager>
#include <QTimer>
#include <QTranslator>
#include <QUrl>

namespace {

ProxySettings toProxySettings(const NetworkSettings &network)
{
    ProxySettings settings;
    settings.mode = network.proxyMode == QStringLiteral("none")
        ? ProxyMode::None
        : network.proxyMode == QStringLiteral("manual") ? ProxyMode::Manual
                                                        : ProxyMode::System;
    settings.type = network.proxyType == QStringLiteral("socks5") ? ProxyType::Socks5
                                                                  : ProxyType::Http;
    settings.host = network.proxyHost;
    settings.port = quint16(network.proxyPort);
    settings.authEnabled = network.proxyAuth;
    settings.user = network.proxyUser;
    settings.password = network.proxyPassword;
    return settings;
}

// A message box must not block the startup command: a nested exec() loop
// before the grab or the paste would steal the foreground from the
// application the user is translating in.
void showNonModalMessage(QWidget *parent, const QString &title, const QString &text,
                         QMessageBox::Icon icon)
{
    auto *box = new QMessageBox(icon, title, text, QMessageBox::Ok, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

} // namespace

AppController::AppController(SingleInstance *instance, SettingsStore *settings,
                             const Options &options, QObject *parent)
    : QObject(parent)
    , m_instance(instance)
    , m_settings(settings)
    , m_options(options)
{
}

AppController::~AppController() = default;

void AppController::start()
{
#ifdef Q_OS_LINUX
    m_waylandSession = Platform::isWaylandSession();
#endif

    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};

    const QIcon icon = AppIcon::create();
    QApplication::setWindowIcon(icon);

    m_trayAvailable = TrayIcon::isAvailable();

    applyUiLanguage(settings.general.uiLanguage);

    createTranslation();
    createProofreading();
    connect(m_translations, &TranslationManager::activeServiceChanged, this,
            &AppController::onActiveServiceChanged);

    m_mainWindow = std::make_unique<MainWindow>();
    m_mainWindow->setCloseHidesToTray(m_trayAvailable);
    m_mainWindow->setAutoTranslateDelay(settings.translation.autoTranslateDelayMs);
    if (!settings.mainWindow.geometry.isEmpty())
        m_mainWindow->restoreGeometry(settings.mainWindow.geometry);
    if (!settings.mainWindow.state.isEmpty())
        m_mainWindow->restoreState(settings.mainWindow.state);
    initMainWindowLanguages();
    connect(m_mainWindow.get(), &MainWindow::translateRequested, this,
            &AppController::translateInMainWindow);
    connect(m_mainWindow.get(), &MainWindow::serviceChanged, this,
            &AppController::selectService);
    updateProofreadingUi();

    if (m_trayAvailable) {
        m_tray = new TrayIcon(icon, this);
        connect(m_tray, &TrayIcon::showWindowRequested, this, &AppController::showMainWindow);
        connect(m_tray, &TrayIcon::toggleWindowRequested, this, &AppController::toggleMainWindow);
        connect(m_tray, &TrayIcon::checkTextRequested, this,
                &AppController::showProofreadingWindow);
        connect(m_tray, &TrayIcon::serviceSelected, this, &AppController::selectService);
        connect(m_tray, &TrayIcon::settingsRequested, this, &AppController::showSettings);
        connect(m_tray, &TrayIcon::quitRequested, this, &AppController::quit);
        m_tray->show();
    } else {
        qCWarning(lcApp) << "System tray is not available; closing the window quits";
        // Without a tray, the last closed window has to end the application.
        QApplication::setQuitOnLastWindowClosed(true);
    }
    // The tray item's visibility belongs to this call and the tray exists only
    // now; the earlier call above cannot set it.
    updateProofreadingUi();

    if (m_waylandSession) {
        const QString title = tr("Limited Wayland support");
        const QString message =
            tr("Global hotkeys require the GlobalShortcuts portal. If this desktop does not "
               "provide it, copy the selected text with Ctrl+C and use the CLI commands or a "
               "desktop shortcut; in-place replacement copies the translation to the clipboard "
               "instead of pasting it.");
        if (m_tray)
            m_tray->showMessage(title, message);
        else
            showNonModalMessage(m_mainWindow.get(), title, message, QMessageBox::Information);
    }

    createHotkeys();
    updateServiceSelectors();

    if (m_settings) {
        connect(m_settings, &SettingsStore::changed, this, &AppController::applySettings);
    }

    if (!Autostart::sync(settings.general.autostart)) {
        qCWarning(lcApp) << "Could not synchronize the autostart entry";
        if (m_tray) {
            m_tray->showMessage(tr("Autostart"),
                                tr("Could not update the autostart entry."));
        }
    }

    connect(m_instance, &SingleInstance::commandRequested, this,
            &AppController::executeCommand);

    // Let the window close for real when the app quits or the session ends.
    connect(qApp, &QCoreApplication::aboutToQuit, this, &AppController::prepareForQuit);
    connect(qApp, &QGuiApplication::commitDataRequest, this,
            [this](QSessionManager &) { prepareForQuit(); });

    // A normal start forwards Activate, but it still uses the ordinary startup
    // path below: only a scenario command suppresses the main window and runs
    // after the tray, hotkeys, autostart, and signal wiring.
    const bool hasStartupCommand = m_options.command == SingleInstance::Command::TranslatePopup
        || m_options.command == SingleInstance::Command::TranslateMain
        || m_options.command == SingleInstance::Command::TranslateInplace
        || m_options.command == SingleInstance::Command::ProofreadSelection;
    m_showMainWindowAfterInPlace =
        !m_trayAvailable && m_options.command == SingleInstance::Command::TranslateInplace;

    if (!hasStartupCommand) {
        const bool startHidden = m_options.startHidden || settings.general.startMinimized;
        if (!startHidden || !m_trayAvailable) {
            showMainWindow();
            if (!m_trayAvailable)
                showTrayUnavailableWarning();
        }
    }

    if (hasStartupCommand)
        executeCommand(m_options.command);
}

void AppController::executeCommand(SingleInstance::Command command)
{
    switch (command) {
    case SingleInstance::Command::Activate:
        showMainWindow();
        break;
    case SingleInstance::Command::TranslatePopup:
        translateSelectionInPopup();
        break;
    case SingleInstance::Command::TranslateMain:
        translateSelectionInMainWindow();
        break;
    case SingleInstance::Command::TranslateInplace:
        translateSelectionInPlace();
        break;
    case SingleInstance::Command::ProofreadSelection:
        proofreadSelectionInPlace();
        break;
    case SingleInstance::Command::None:
        break;
    }
}

void AppController::createTranslation()
{
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};

    m_network = new NetworkManager(this);
    m_network->setTimeoutMs(settings.network.timeoutMs);
    m_network->applyProxy(toProxySettings(settings.network));
    m_translations = new TranslationManager(this);
    m_translations->setMaxLength(settings.translation.maxLength);
    m_translations->setPrimaryLanguage(settings.translation.primaryLang);
    m_translations->setSecondaryLanguage(settings.translation.secondaryLang);
    m_translations->setFallbackService(settings.translation.fallbackService);

    // Provider order: keep in sync with the Services page and fallbackServiceIds().
    // The main-window and tray pickers follow this order through
    // updateServiceSelectors(), which iterates the registered services.
    m_google = new GoogleTranslateService(m_network);
    m_yandexWeb = new YandexWebService(m_network);
    m_bingWeb = new BingWebService(m_network);
    m_deepl = new DeepLService(m_network);
    m_llm = new OpenAiCompatibleService(m_network);
    m_mymemory = new MyMemoryService(m_network);
    m_mozhi = new MozhiService(m_network);
    m_reverso = new ReversoService(m_network);
    m_duckduckgo = new DuckDuckGoService(m_network);
    m_libreTranslate = new LibreTranslateService(m_network);
    m_google->applySettings(settings);
    m_yandexWeb->applySettings(settings);
    m_bingWeb->applySettings(settings);
    m_deepl->applySettings(settings);
    m_llm->applySettings(settings);
    m_mymemory->applySettings(settings);
    m_mozhi->applySettings(settings);
    m_reverso->applySettings(settings);
    m_duckduckgo->applySettings(settings);
    m_libreTranslate->applySettings(settings);
    m_translations->registerService(m_google);
    m_translations->registerService(m_yandexWeb);
    m_translations->registerService(m_bingWeb);
    m_translations->registerService(m_deepl);
    m_translations->registerService(m_llm);
    m_translations->registerService(m_mymemory);
    m_translations->registerService(m_mozhi);
    m_translations->registerService(m_reverso);
    m_translations->registerService(m_duckduckgo);
    m_translations->registerService(m_libreTranslate);

    if (m_translations->service(settings.translation.service))
        m_translations->setActiveService(settings.translation.service);
    else if (!settings.translation.service.isEmpty())
        qCWarning(lcApp) << "Configured service is not available:"
                         << settings.translation.service;
}

void AppController::createProofreading()
{
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};

    m_proofreading = new ProofreadingManager(this);

    m_languageTool = new LanguageToolService(m_network);
    m_languageTool->applySettings(settings);
    m_proofreading->registerService(m_languageTool);

    // Registered after LanguageTool, which therefore stays the first service
    // and the default for a stored id the manager cannot resolve.
    m_llmProofreading = new LlmProofreadingService(m_network);
    m_llmProofreading->applySettings(settings);
    m_proofreading->registerService(m_llmProofreading);
    // An unknown id is ignored by the manager with its fixed warning; the
    // settings normalise it to "languagetool".
    m_proofreading->setActiveService(settings.proofreading.provider);
    connect(m_proofreading, &ProofreadingManager::activeServiceChanged, this,
            [this](const QString &) { updateProofreadingUi(); });
}

void AppController::createHotkeys()
{
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};

    m_pauseInFullscreen = settings.hotkeys.pauseInFullscreen;
    m_fullscreenAppActive =
        m_pauseInFullscreen && Platform::isFullscreenForegroundWindow();
    m_hotkeys = new HotkeyManager(this);
    m_hotkeyWarnings.clear();
    if (m_fullscreenAppActive)
        m_hotkeys->setSuspended(true);

    if (m_tray) {
        connect(m_tray, &TrayIcon::hotkeysPauseToggled, this, [this](bool paused) {
            m_hotkeysPaused = paused;
            updateHotkeySuspension();
        });
        m_tray->setHotkeysPaused(m_hotkeysPaused);
    }

    m_grabber = new SelectionGrabber(this);
    m_grabber->setMaxLength(m_translations->maxLength());
    m_grabber->setRestoreClipboard(settings.general.restoreClipboard);
#if defined(Q_OS_WIN)
    m_grabber->setHerdrCopyWithShift(settings.general.herdrCopyWithShift);
#endif

    connect(m_hotkeys, &HotkeyManager::activated, this, [this](HotkeyAction action) {
        switch (action) {
        case HotkeyAction::TranslateToPopup:
            translateSelectionInPopup();
            break;
        case HotkeyAction::TranslateAndReplace:
            translateSelectionInPlace();
            break;
        case HotkeyAction::TranslateToMainWindow:
            translateSelectionInMainWindow();
            break;
        case HotkeyAction::ShowMainWindow:
            showMainWindow();
            break;
        case HotkeyAction::ProofreadSelection:
            proofreadSelectionInPlace();
            break;
        case HotkeyAction::ProofreadAndReplace:
            proofreadSelectionAndReplace();
            break;
        }
    });

    connect(m_hotkeys, &HotkeyManager::registrationFailed, this,
            [this](HotkeyAction action, const QKeySequence &sequence, const QString &reason) {
                const QString keys = sequence.toString(QKeySequence::NativeText);
                qCWarning(lcApp) << "Hotkey" << keys << "is unavailable:" << reason;
                m_hotkeyWarnings.record(static_cast<int>(action), keys);
            });

    const auto registerHotkey = [this](HotkeyAction action, const QKeySequence &sequence) {
        if (!sequence.isEmpty())
            m_hotkeys->registerHotkey(action, sequence);
    };
    registerHotkey(HotkeyAction::TranslateToPopup, settings.hotkeys.popup);
    registerHotkey(HotkeyAction::TranslateAndReplace, settings.hotkeys.replaceSelection);
    registerHotkey(HotkeyAction::TranslateToMainWindow, settings.hotkeys.mainWindow);
    registerHotkey(HotkeyAction::ShowMainWindow, settings.hotkeys.showMainWindow);
    registerHotkey(HotkeyAction::ProofreadSelection, settings.proofreading.hotkey);
    registerHotkey(HotkeyAction::ProofreadAndReplace,
                   settings.proofreading.replaceHotkey);
    updateTrayToolTip();

    m_fullscreenTimer = new QTimer(this);
    m_fullscreenTimer->setInterval(500);
    connect(m_fullscreenTimer, &QTimer::timeout, this, &AppController::updateFullscreenState);
    m_fullscreenTimer->start();
}

void AppController::updateHotkeySuspension()
{
    if (!m_hotkeys)
        return;
    const bool suspended = m_hotkeyEditing || m_hotkeysPaused || m_fullscreenAppActive;
    m_hotkeys->setSuspended(suspended);
}

void AppController::updateFullscreenState()
{
    if (!m_hotkeys)
        return;
    const bool active =
        m_pauseInFullscreen && Platform::isFullscreenForegroundWindow();
    if (active == m_fullscreenAppActive)
        return;
    m_fullscreenAppActive = active;
    qCDebug(lcApp) << (active ? "Fullscreen foreground app detected; hotkeys paused"
                              : "Fullscreen foreground app ended; hotkeys resumed");
    updateHotkeySuspension();
}

void AppController::updateTrayToolTip()
{
    if (!m_tray || !m_hotkeys)
        return;

    QStringList keys;
    for (const HotkeyAction action :
         {HotkeyAction::TranslateToPopup, HotkeyAction::TranslateAndReplace,
          HotkeyAction::TranslateToMainWindow, HotkeyAction::ShowMainWindow,
          HotkeyAction::ProofreadSelection, HotkeyAction::ProofreadAndReplace}) {
        const QKeySequence sequence = m_hotkeys->hotkey(action);
        if (!sequence.isEmpty())
            keys << sequence.toString(QKeySequence::NativeText);
    }

    m_tray->setToolTip(keys.isEmpty()
                           ? AppInfo::name()
                           : tr("%1 — %2").arg(AppInfo::name(), keys.join(QStringLiteral(" / "))));
}

void AppController::retryUnavailableHotkeys()
{
    if (!m_hotkeys || m_hotkeyWarnings.isEmpty())
        return;
    // A suspended manager only remembers the sequence, and a Wayland retry
    // would show the desktop's shortcut dialog again.
    if (m_hotkeys->isSuspended() || m_waylandSession)
        return;
    const QList<int> actions = m_hotkeyWarnings.actions();
    for (const int action : actions) {
        m_hotkeyWarnings.forget(action);
        const QKeySequence sequence = m_hotkeys->hotkey(static_cast<HotkeyAction>(action));
        if (!sequence.isEmpty())
            m_hotkeys->registerHotkey(static_cast<HotkeyAction>(action), sequence);
    }
}

void AppController::applyUiLanguage(const QString &code)
{
    const QString language = UiLanguages::normalize(code);

    if (m_translator) {
        QApplication::removeTranslator(m_translator);
        delete m_translator;
        m_translator = nullptr;
    }
    if (m_qtTranslator) {
        QApplication::removeTranslator(m_qtTranslator);
        delete m_qtTranslator;
        m_qtTranslator = nullptr;
    }

    const QString resource = UiLanguages::resourceFor(language);
    if (!resource.isEmpty()) {
        auto *translator = new QTranslator(this);
        if (translator->load(resource)) {
            m_translator = translator;
            QApplication::installTranslator(translator);
        } else {
            qCWarning(lcApp) << "Cannot load the UI translation" << language;
            delete translator;
        }
    }

    const QString qtFile = UiLanguages::qtTranslationFile(language);
    if (!qtFile.isEmpty()) {
        const QStringList directories = {
            QDir::cleanPath(QCoreApplication::applicationDirPath()
                            + QStringLiteral("/../translations")),
            QLibraryInfo::path(QLibraryInfo::TranslationsPath),
        };
        for (const QString &directory : directories) {
            auto *translator = new QTranslator(this);
            if (translator->load(qtFile, directory)) {
                m_qtTranslator = translator;
                QApplication::installTranslator(translator);
                qCInfo(lcApp) << "Loaded Qt translation" << qtFile << "from" << directory;
                break;
            }
            delete translator;
        }
        if (!m_qtTranslator)
            qCWarning(lcApp) << "Cannot load the Qt translation" << qtFile;
    }

    QApplication::setLayoutDirection(language == QStringLiteral("ar")
                                         ? Qt::RightToLeft
                                         : Qt::LeftToRight);

    // updateLanguageConfiguration() rebuilds the language lists with the new
    // translations; top-level widgets get LanguageChange for their own labels.
    QEvent languageChange(QEvent::LanguageChange);
    const auto widgets = QApplication::topLevelWidgets();
    for (QWidget *widget : widgets)
        QCoreApplication::sendEvent(widget, &languageChange);

    if (m_tray)
        m_tray->retranslate();
    if (m_mainWindow)
        m_mainWindow->retranslateUi();
    if (m_popup) {
        m_popup->hide();
        m_popup.reset();
    }

    updateLanguageConfiguration();
    updateTrayToolTip();
}

void AppController::initMainWindowLanguages()
{
    updateLanguageConfiguration();
}

void AppController::updateLanguageConfiguration()
{
    TranslationService *service = m_translations ? m_translations->activeService() : nullptr;
    if (!service || !m_mainWindow)
        return;

    const QStringList sourceLanguages = service->sourceLanguages();
    m_targetLanguages = service->targetLanguages();

    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    QString source = settings.translation.sourceLang;
    if (source != Languages::autoCode() && !sourceLanguages.contains(source))
        source = Languages::autoCode();

    QString target = Languages::closest(service->id(), settings.translation.primaryLang,
                                        Languages::Direction::Target);

    m_sourceLanguage = source;
    m_targetLanguage = target;

    m_mainWindow->setLanguages(sourceLanguages, m_targetLanguages);
    m_mainWindow->setSourceLanguage(m_sourceLanguage);
    m_mainWindow->setTargetLanguage(m_targetLanguage);

    if (m_popup) {
        m_popup->setLanguages(m_targetLanguages);
        m_popup->setTargetLanguage(m_targetLanguage);
        m_popup->setServiceName(service->displayName());
        m_popup->setPreferredWidth(settings.popup.width);
        m_popup->setAutoCloseOnFocusLoss(settings.popup.autoCloseOnFocusLoss);
    }

    updateServiceSelectors();
}

void AppController::updateServiceSelectors()
{
    if (!m_translations)
        return;

    const TranslationService *active = m_translations->activeService();
    const QString activeId = active ? active->id() : QString();

    QList<MainWindow::ServiceEntry> mainWindowServices;
    QList<TrayIcon::ServiceEntry> trayServices;
    for (const TranslationService *service : m_translations->services()) {
        mainWindowServices.append({service->id(), service->displayName()});
        trayServices.append({service->id(), service->displayName()});
    }

    if (m_mainWindow)
        m_mainWindow->setServices(mainWindowServices, activeId);
    if (m_tray)
        m_tray->setServices(trayServices, activeId);
}

void AppController::onActiveServiceChanged(const QString &)
{
    updateLanguageConfiguration();
}

void AppController::selectService(const QString &id)
{
    if (!m_translations || !m_translations->service(id))
        return;

    const TranslationService *active = m_translations->activeService();
    if (active && active->id() != id)
        m_translations->setActiveService(id);

    if (m_settings && m_settings->current().translation.service != id) {
        AppSettings settings = m_settings->current();
        settings.translation.service = id;
        m_settings->save(settings);
    }
    updateServiceSelectors();
}

void AppController::applySettings(const AppSettings &oldSettings,
                                  const AppSettings &newSettings)
{
    if (m_quitting)
        return;

    const auto updateHotkey = [this](HotkeyAction action, const QKeySequence &oldSequence,
                                     const QKeySequence &newSequence) {
        if (oldSequence == newSequence)
            return;
        m_hotkeyWarnings.forget(static_cast<int>(action));
        if (newSequence.isEmpty())
            m_hotkeys->unregisterHotkey(action);
        else
            m_hotkeys->registerHotkey(action, newSequence);
    };

    updateHotkey(HotkeyAction::TranslateToPopup, oldSettings.hotkeys.popup,
                 newSettings.hotkeys.popup);
    updateHotkey(HotkeyAction::TranslateAndReplace, oldSettings.hotkeys.replaceSelection,
                 newSettings.hotkeys.replaceSelection);
    updateHotkey(HotkeyAction::TranslateToMainWindow, oldSettings.hotkeys.mainWindow,
                 newSettings.hotkeys.mainWindow);
    updateHotkey(HotkeyAction::ShowMainWindow, oldSettings.hotkeys.showMainWindow,
                 newSettings.hotkeys.showMainWindow);
    updateHotkey(HotkeyAction::ProofreadSelection, oldSettings.proofreading.hotkey,
                 newSettings.proofreading.hotkey);
    updateHotkey(HotkeyAction::ProofreadAndReplace, oldSettings.proofreading.replaceHotkey,
                 newSettings.proofreading.replaceHotkey);
    if (oldSettings.hotkeys.pauseInFullscreen != newSettings.hotkeys.pauseInFullscreen) {
        m_pauseInFullscreen = newSettings.hotkeys.pauseInFullscreen;
        updateFullscreenState();
    }
    updateTrayToolTip();

    if (oldSettings.general.restoreClipboard != newSettings.general.restoreClipboard)
        m_grabber->setRestoreClipboard(newSettings.general.restoreClipboard);
#if defined(Q_OS_WIN)
    m_grabber->setHerdrCopyWithShift(newSettings.general.herdrCopyWithShift);
#endif

    if (oldSettings.translation.maxLength != newSettings.translation.maxLength) {
        m_translations->setMaxLength(newSettings.translation.maxLength);
        m_grabber->setMaxLength(newSettings.translation.maxLength);
    }

    if (oldSettings.translation.autoTranslateDelayMs
        != newSettings.translation.autoTranslateDelayMs) {
        m_mainWindow->setAutoTranslateDelay(newSettings.translation.autoTranslateDelayMs);
    }

    if (m_translations->fallbackService() != newSettings.translation.fallbackService)
        m_translations->setFallbackService(newSettings.translation.fallbackService);

    if (oldSettings.network.timeoutMs != newSettings.network.timeoutMs)
        m_network->setTimeoutMs(newSettings.network.timeoutMs);

    if (oldSettings.network.proxyMode != newSettings.network.proxyMode
        || oldSettings.network.proxyType != newSettings.network.proxyType
        || oldSettings.network.proxyHost != newSettings.network.proxyHost
        || oldSettings.network.proxyPort != newSettings.network.proxyPort
        || oldSettings.network.proxyAuth != newSettings.network.proxyAuth
        || oldSettings.network.proxyUser != newSettings.network.proxyUser
        || oldSettings.network.proxyPassword != newSettings.network.proxyPassword) {
        m_network->applyProxy(toProxySettings(newSettings.network));
    }

    if (m_google)
        m_google->applySettings(newSettings);
    if (m_deepl)
        m_deepl->applySettings(newSettings);
    if (m_llm)
        m_llm->applySettings(newSettings);
    if (m_mymemory)
        m_mymemory->applySettings(newSettings);
    if (m_mozhi)
        m_mozhi->applySettings(newSettings);
    if (m_yandexWeb)
        m_yandexWeb->applySettings(newSettings);
    if (m_bingWeb)
        m_bingWeb->applySettings(newSettings);
    if (m_reverso)
        m_reverso->applySettings(newSettings);
    if (m_duckduckgo)
        m_duckduckgo->applySettings(newSettings);
    if (m_libreTranslate)
        m_libreTranslate->applySettings(newSettings);
    if (m_languageTool)
        m_languageTool->applySettings(newSettings);
    if (m_llmProofreading)
        m_llmProofreading->applySettings(newSettings);
    if (m_proofreading) {
        if (oldSettings.proofreading.provider != newSettings.proofreading.provider)
            m_proofreading->setActiveService(newSettings.proofreading.provider);
    }

    if (oldSettings.proofreading.enabled && !newSettings.proofreading.enabled) {
        // An open confirmation belongs to a feature that has just been turned
        // off; nothing may be replaced or copied from it afterwards. The
        // checking window's availability update clears it and cancels the
        // check; hide it here like the popup.
        closeProofreadingPopup();
        if (m_proofreadingWindow)
            m_proofreadingWindow->hide();
    }

    // A cached translation from the old service mode or variant must not be
    // reused. The active reply keeps its captured endpoint, so it is not
    // cancelled here.
    if (oldSettings.google.mode != newSettings.google.mode
        || oldSettings.deepl.mode != newSettings.deepl.mode
        || oldSettings.deepl.englishVariant != newSettings.deepl.englishVariant) {
        m_translations->clearCache();
    }

    // A cached translation from the old instance or engine must not be
    // reused. The active reply keeps its captured endpoint, so it is not
    // cancelled here.
    if (oldSettings.mozhi.instance != newSettings.mozhi.instance
        || oldSettings.mozhi.engine != newSettings.mozhi.engine) {
        m_translations->clearCache();
    }

    // A cached translation from another server must not be reused. The active
    // reply keeps its captured endpoint and key, so it is not cancelled here; a
    // key change alone does not clear the cache, because the cached results came
    // from the same server.
    if (oldSettings.libretranslate.baseUrl != newSettings.libretranslate.baseUrl) {
        m_translations->clearCache();
    }

    if (oldSettings.llm.model != newSettings.llm.model
        || oldSettings.llm.baseUrl != newSettings.llm.baseUrl) {
        m_translations->clearCache();
        updateServiceSelectors();
    }

    if (oldSettings.translation.service != newSettings.translation.service) {
        TranslationService *service =
            m_translations->service(newSettings.translation.service);
        if (!service) {
            qCWarning(lcApp) << "Configured service is not available:"
                             << newSettings.translation.service;
        } else {
            m_translations->setActiveService(newSettings.translation.service);
        }
    }

    if (oldSettings.translation.service != newSettings.translation.service
        || oldSettings.translation.sourceLang != newSettings.translation.sourceLang
        || oldSettings.translation.primaryLang != newSettings.translation.primaryLang
        || oldSettings.translation.secondaryLang != newSettings.translation.secondaryLang) {
        if (oldSettings.translation.primaryLang != newSettings.translation.primaryLang)
            m_translations->setPrimaryLanguage(newSettings.translation.primaryLang);
        if (oldSettings.translation.secondaryLang != newSettings.translation.secondaryLang)
            m_translations->setSecondaryLanguage(newSettings.translation.secondaryLang);
        updateLanguageConfiguration();
    }

    if (m_popup) {
        if (oldSettings.popup.width != newSettings.popup.width)
            m_popup->setPreferredWidth(newSettings.popup.width);
        if (oldSettings.popup.autoCloseOnFocusLoss
            != newSettings.popup.autoCloseOnFocusLoss) {
            m_popup->setAutoCloseOnFocusLoss(newSettings.popup.autoCloseOnFocusLoss);
        }
    }

    if (oldSettings.general.autostart != newSettings.general.autostart) {
        if (!Autostart::sync(newSettings.general.autostart)) {
            qCWarning(lcApp) << "Could not update the autostart entry";
            if (m_tray) {
                m_tray->showMessage(tr("Autostart"),
                                    tr("Could not update the autostart entry."));
            }
        }
    }

    if (oldSettings.general.uiLanguage != newSettings.general.uiLanguage)
        applyUiLanguage(newSettings.general.uiLanguage);

    updateProofreadingUi();
}

void AppController::showSettings()
{
    if (!m_settings)
        return;

    const TranslationService *service = m_translations->activeService();
    const bool secretStorageAvailable = SecretProtector::isAvailable();
    QList<QPair<QString, QString>> fallbackServices;
    for (const QString &id : fallbackServiceIds()) {
        const TranslationService *candidate = m_translations->service(id);
        if (candidate)
            fallbackServices.append({id, candidate->displayName()});
    }

    QList<SettingsDialog::ProofreadingProvider> proofreadingProviders;
    if (m_proofreading) {
        for (const ProofreadingService *provider : m_proofreading->services()) {
            proofreadingProviders.append({provider->id(), provider->displayName(),
                                          provider->languages(),
                                          provider->supportsAutoLanguage()});
        }
    }

    SettingsDialog dialog(m_settings->current(),
                          service ? service->sourceLanguages() : QStringList(),
                          service ? service->targetLanguages() : QStringList(),
                          Autostart::isApproved(), fallbackServices, !secretStorageAvailable,
                          proofreadingProviders, m_mainWindow.get());
    if (m_hotkeys) {
        retryUnavailableHotkeys();
        dialog.setUnavailableHotkeys(m_hotkeyWarnings.sequences());
        connect(&dialog, &SettingsDialog::hotkeyEditingChanged, this,
                [this](bool editing) {
                    m_hotkeyEditing = editing;
                    updateHotkeySuspension();
                });
    }

    QPointer<SettingsDialog> dialogGuard(&dialog);
    connect(&dialog, &SettingsDialog::deepLKeyCheckRequested, this,
            [this, dialogGuard](const QString &key) {
                if (!m_deepl) {
                    if (dialogGuard) {
                        dialogGuard->showDeepLKeyCheckResult(
                            false, tr("DeepL is not available."));
                    }
                    return;
                }
                m_deepl->checkKey(key, [dialogGuard](bool ok, const QString &message) {
                    if (dialogGuard)
                        dialogGuard->showDeepLKeyCheckResult(ok, message);
                });
            });

    connect(&dialog, &SettingsDialog::llmModelsRequested, this,
            [this, dialogGuard](const QString &baseUrl, const QString &key) {
                if (!m_llm) {
                    if (dialogGuard)
                        dialogGuard->showLlmModels(
                            false, tr("The OpenAI-compatible provider is not available."), {});
                    return;
                }

                // The dialog values have not been saved yet, so use a temporary
                // network manager: Load models must honor the edited proxy and
                // timeout without disturbing an in-flight translation.
                const AppSettings current = m_settings ? m_settings->current() : AppSettings{};
                const NetworkSettings networkSettings =
                    dialogGuard ? dialogGuard->settings().network : current.network;
                auto *network = new NetworkManager(this);
                network->setTimeoutMs(networkSettings.timeoutMs);
                network->applyProxy(toProxySettings(networkSettings));
                auto *service = new OpenAiCompatibleService(network, network);
                service->loadModels(
                    baseUrl, key,
                    [dialogGuard, service, network](bool ok, const QString &message,
                                                    const QStringList &models) {
                        if (dialogGuard)
                            dialogGuard->showLlmModels(ok, message, models);
                        service->deleteLater();
                        network->deleteLater();
                    });
            });

    connect(&dialog, &SettingsDialog::proxyTestRequested, this, [this, dialogGuard] {
        if (!dialogGuard)
            return;
        const NetworkSettings network = dialogGuard->settings().network;
        m_network->testProxy(
            toProxySettings(network), QUrl(QStringLiteral("https://www.gstatic.com/generate_204")),
            [dialogGuard](bool ok, const QString &message) {
                if (dialogGuard)
                    dialogGuard->showProxyTestResult(ok, message);
            });
    });

    if (dialog.exec() == QDialog::Accepted) {
        m_settings->save(dialog.settings());
        // A keyring that worked when the dialog opened and failed during the
        // save must not switch to plaintext silently.
        if (secretStorageAvailable && !SecretProtector::isAvailable()) {
            QMessageBox::warning(
                m_mainWindow.get(), QString(),
                tr("Secrets are stored unencrypted in a file readable only by your user "
                   "because the system keyring is unavailable."));
        }
    }

    if (m_hotkeys) {
        m_hotkeyEditing = false;
        updateHotkeySuspension();
    }
}

void AppController::translateInMainWindow(const TranslationRequest &request)
{
    // Cancels the previous main-window request; its finished() arrives right
    // here with Cancelled and is ignored below.
    TranslationReply *reply =
        m_translations->translate(request, TranslationManager::Channel::MainWindow);
    reply->setParent(this); // freed with the controller if still pending at exit
    m_mainWindowReply = reply;
    m_mainWindow->showTranslationStarted();

    connect(reply, &TranslationReply::finished, this, [this, reply] {
        if (reply == m_mainWindowReply && reply->result().error != TranslationError::Cancelled)
            m_mainWindow->showResult(reply->result());
        reply->deleteLater();
    });
}

void AppController::checkInProofreadingWindow(const QString &text)
{
    if (!m_proofreading)
        return;
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    const ProofreadingRequest request{text, settings.proofreading.language,
                                     settings.proofreading.categories};

    // Cancels the previous window check; its finished() arrives right here with
    // Cancelled and is ignored below.
    ProofreadingReply *reply =
        m_proofreading->check(request, ProofreadingManager::Channel::Window);
    reply->setParent(this); // freed with the controller if still pending at exit
    m_windowCheck = reply;

    // The window shows "Checking…" itself before it emits checkRequested().
    connect(reply, &ProofreadingReply::finished, this, [this, reply] {
        if (reply == m_windowCheck && reply->result().error != TranslationError::Cancelled) {
            if (m_proofreadingWindow)
                m_proofreadingWindow->showProofreadingResult(reply->result());
        }
        reply->deleteLater();
    });
}

void AppController::showProofreadingWindow()
{
    if (!m_proofreadingWindow) {
        m_proofreadingWindow = std::make_unique<ProofreadingWindow>();
        connect(m_proofreadingWindow.get(), &ProofreadingWindow::checkRequested, this,
                &AppController::checkInProofreadingWindow);
        connect(m_proofreadingWindow.get(), &ProofreadingWindow::checkCancelled, this, [this] {
            if (m_proofreading)
                m_proofreading->cancel(ProofreadingManager::Channel::Window);
        });
        updateProofreadingUi();
    }
    m_proofreadingWindow->showAndActivate();
}

void AppController::updateProofreadingUi()
{
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    const bool available = m_proofreading && m_proofreading->activeService() != nullptr
        && settings.proofreading.enabled;
    if (m_proofreadingWindow)
        m_proofreadingWindow->setProofreadingAvailable(available);
    if (m_tray)
        m_tray->setCheckTextVisible(available);
    if (!available && m_proofreadingWindow)
        m_proofreadingWindow->hide();
}

void AppController::translateSelectionInMainWindow()
{
    if (m_grabber->isBusy()) {
        // Showing or activating the window now would steal the focus from the
        // application whose selection is still being copied.
        qCDebug(lcApp) << "Ctrl+W ignored: a selection grab is already in progress";
        return;
    }

    // A new selection action supersedes the external proofreading
    // confirmation: its captured selection is stale, and its Replace handler
    // must not race with the grab below over the shared clipboard.
    closeProofreadingPopup();

    // The window is shown only after the selection has been copied: showing it
    // earlier would move the focus and Ctrl+C would go to our own window.
    m_grabber->grab([this](const QString &text) {
        showMainWindow();
        if (!text.isEmpty())
            m_mainWindow->translateText(text);
    });
}

PopupWindow *AppController::ensurePopup()
{
    if (m_popup)
        return m_popup.get();

    m_popup = std::make_unique<PopupWindow>();
    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    m_popup->setPreferredWidth(settings.popup.width);
    m_popup->setAutoCloseOnFocusLoss(settings.popup.autoCloseOnFocusLoss);
    m_popup->setLanguages(m_targetLanguages);
    m_popup->setTargetLanguage(m_targetLanguage);
    if (const TranslationService *service = m_translations->activeService())
        m_popup->setServiceName(service->displayName());

    connect(m_popup.get(), &PopupWindow::translateRequested, this,
            &AppController::translateInPopup);
    connect(m_popup.get(), &PopupWindow::openInMainWindowRequested, this,
            &AppController::openPopupInMainWindow);
    connect(m_popup.get(), &PopupWindow::closed, this, [this] {
        // The window is gone; an answer that is still on its way must not
        // pop it up again or replace the next request.
        m_popupReply = nullptr;
        m_translations->cancel(TranslationManager::Channel::Popup);
    });
    return m_popup.get();
}

void AppController::translateSelectionInPopup()
{
    if (m_grabber->isBusy()) {
        // A selection grab is already talking to the source application;
        // activating the popup now would break Ctrl+C.
        qCDebug(lcApp) << "Ctrl+Q ignored: a selection grab is already in progress";
        return;
    }

    // A new selection action supersedes the external proofreading
    // confirmation: its captured selection is stale, and its Replace handler
    // must not race with the grab below over the shared clipboard.
    closeProofreadingPopup();

    // The anchor must be the cursor position at the moment of the hotkey:
    // the user may move the mouse while the selection is being copied.
    const QPoint anchor = QCursor::pos();
    QElapsedTimer timer;
    timer.start();

    m_grabber->grab([this, anchor, timer](const QString &text) {
        // Without a tray nothing may stay hidden in the background, so the
        // main window appears once the selection has been copied: before the
        // grab it would move the focus and break Ctrl+C.
        if (!m_trayAvailable)
            showMainWindow();

        PopupWindow *popup = ensurePopup();
        if (text.isEmpty()) {
            m_popupReply = nullptr;
            m_translations->cancel(TranslationManager::Channel::Popup);
            popup->showNoSelection(anchor);
            qCDebug(lcApp) << "Popup shown (nothing selected) in" << timer.elapsed() << "ms";
            return;
        }

        const TranslationRequest request{text, m_sourceLanguage,
                                         popup->targetLanguage()};
        popup->showLoading(request, anchor);
        qCDebug(lcApp) << "Popup shown in" << timer.elapsed() << "ms after Ctrl+Q";
    });
}

void AppController::translateInPopup(const TranslationRequest &request)
{
    // Cancels the previous popup request; its finished() arrives right here
    // with Cancelled and is ignored below.
    TranslationReply *reply =
        m_translations->translate(request, TranslationManager::Channel::Popup);
    reply->setParent(this); // freed with the controller if still pending at exit
    m_popupReply = reply;

    connect(reply, &TranslationReply::finished, this, [this, reply] {
        if (reply == m_popupReply) {
            m_popupReply = nullptr;
            if (m_popup && reply->result().error != TranslationError::Cancelled)
                m_popup->showResult(reply->result());
        }
        reply->deleteLater();
    });
}

void AppController::translateSelectionInPlace()
{
    if (m_grabber->isBusy()) {
        // A grab is already talking to the source application; sending
        // another Ctrl+C or pasting now would break both operations.
        qCDebug(lcApp) << "Ctrl+Shift+Q ignored: a selection grab is already in progress";
        return;
    }

    // A new selection action supersedes the external proofreading
    // confirmation: its captured selection is stale, and its Replace handler
    // must not race with the grab and paste below over the shared clipboard.
    closeProofreadingPopup();

    // A new invocation replaces an unfinished answer from the previous one.
    m_translations->cancel(TranslationManager::Channel::InPlace);
    m_inPlaceReply = nullptr;

    // The window is captured before the grab: it is the window the user is
    // typing in and it must still be foreground when the answer arrives. On
    // Wayland (and when X11 focus is PointerRoot/None) there is no handle; the
    // grabber reads the manually copied clipboard and the answer is put on the
    // clipboard instead of being pasted.
    const quintptr target = Platform::foregroundWindow();

    m_grabber->grab([this, target](const QString &text) {
        if (text.isEmpty()) {
            showInPlaceMessage(tr("Nothing is selected."));
            finishInPlaceCommand();
            return;
        }

        const TranslationRequest request{text, m_sourceLanguage, m_targetLanguage};
        TranslationReply *reply =
            m_translations->translate(request, TranslationManager::Channel::InPlace);
        reply->setParent(this); // freed with the controller if still pending at exit
        m_inPlaceReply = reply;
        m_inPlaceTarget = target;

        connect(reply, &TranslationReply::finished, this, [this, reply] {
            const bool current = reply == m_inPlaceReply;
            if (current)
                m_inPlaceReply = nullptr;
            const TranslationResult result = reply->result();
            reply->deleteLater();

            if (!current || result.error == TranslationError::Cancelled)
                return;
            if (!result.ok()) {
                showInPlaceMessage(TranslationErrorText::forResult(result));
                finishInPlaceCommand();
                return;
            }

            if (m_inPlaceTarget == 0) {
                // No window handle: Wayland, or X11 focus is PointerRoot/None.
                // There is no safe target for synthetic input, so leave the
                // translation on the clipboard.
                QGuiApplication::clipboard()->setText(result.translatedText);
                showInPlaceMessage(
                    tr("Could not paste automatically; the translation is on the clipboard."));
                finishInPlaceCommand();
                return;
            }

            if (!Platform::isForegroundWindow(m_inPlaceTarget)) {
                // Do not paste into whatever window happened to become active
                // while the request was in flight.
                QGuiApplication::clipboard()->setText(result.translatedText);
                showInPlaceMessage(tr("The active window changed; the translation was copied "
                                      "to the clipboard."));
                finishInPlaceCommand();
                return;
            }

            if (Platform::isHerdrWindow(m_inPlaceTarget)) {
                // A paste would land at the program's cursor next to the
                // original instead of replacing it (see Platform::isHerdrWindow).
                QGuiApplication::clipboard()->setText(result.translatedText);
                showInPlaceMessage(tr("The selected text cannot be replaced in a terminal; "
                                      "the translation is on the clipboard."));
                finishInPlaceCommand();
                return;
            }

            pasteText(result.translatedText);
            finishInPlaceCommand();
        });
    });
}

void AppController::proofreadSelectionInPlace()
{
    if (!m_proofreading)
        return;

    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    if (!settings.proofreading.enabled) {
        // The switch is the only consent: while it is off, nothing is copied
        // and no request is made, whichever entry point was used.
        showProofreadingMessage(tr("Enable text checking in Settings → Text checking."));
        return;
    }

    if (m_grabber->isBusy()) {
        // A grab is already talking to the source application; sending
        // another Ctrl+C now would break both operations.
        qCDebug(lcApp) << "Proofread selection ignored: a selection grab is already in progress";
        return;
    }

    // A new invocation replaces the previous check and its confirmation.
    closeProofreadingPopup();

    // A new proofreading invocation supersedes an unfinished translate-and-replace
    // answer: both captured the same selection, and whichever pasted last would
    // overwrite the other. The proofreading action is the newer request.
    m_translations->cancel(TranslationManager::Channel::InPlace);
    m_inPlaceReply = nullptr;

    // The window is captured before the grab: it is the window the user is
    // typing in and it must still be foreground when the confirmation
    // arrives. On Wayland (and when X11 focus is PointerRoot/None) there is no
    // handle; the grabber reads the manually copied clipboard and the
    // corrected text goes to the clipboard instead of being pasted.
    const quintptr target = Platform::foregroundWindow();

    m_grabber->grab([this, target](const QString &text) {
        if (text.isEmpty()) {
            showProofreadingMessage(tr("Nothing is selected."));
            return;
        }

        const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
        const ProofreadingRequest request{text, settings.proofreading.language,
                                          settings.proofreading.categories};

        // The confirmation window appears only after the grab returned:
        // showing it earlier would steal the focus and break Ctrl+C.
        ProofreadingPopupWindow *popup = ensureProofreadingPopup();
        popup->showChecking(text, QCursor::pos());

        ProofreadingReply *reply =
            m_proofreading->check(request, ProofreadingManager::Channel::InPlace);
        reply->setParent(this); // freed with the controller if still pending at exit
        m_inPlaceCheck = reply;
        m_proofreadTarget = target;
        startProofreadingFocusWatch();

        connect(reply, &ProofreadingReply::finished, this, [this, reply, text] {
            const bool current = reply == m_inPlaceCheck;
            if (current)
                m_inPlaceCheck = nullptr;
            const ProofreadingResult result = reply->result();
            reply->deleteLater();

            if (!current || result.error == TranslationError::Cancelled)
                return;
            if (!m_proofreadingPopup || !m_proofreadingPopup->isVisible())
                return;
            if (result.ok() && !result.issues.isEmpty()) {
                // The same text as the popup preview, kept for the
                // confirmation that may arrive after the reply is gone.
                m_proofreadCorrected = ProofreadingText::corrected(text, result.issues);
                m_hasInPlaceCheckResult = true;
            }
            m_proofreadingPopup->showResult(result);
        });
    });
}

void AppController::proofreadSelectionAndReplace()
{
    if (!m_proofreading)
        return;

    const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
    if (!settings.proofreading.enabled) {
        // The switch is the only consent: while it is off, nothing is copied
        // and no request is made, whichever entry point was used.
        showProofreadingMessage(tr("Enable text checking in Settings → Text checking."));
        return;
    }

    if (m_grabber->isBusy()) {
        // A grab is already talking to the source application; sending
        // another Ctrl+C now would break both operations.
        qCDebug(lcApp) << "Proofread and replace ignored: a selection grab is already in progress";
        return;
    }

    // The popup check and the replace check share the external-selection
    // channel: a new invocation cancels the previous one.
    closeProofreadingPopup();

    // A new proofreading invocation supersedes an unfinished translate-and-replace
    // answer: both captured the same selection, and whichever pasted last would
    // overwrite the other. The proofreading action is the newer request.
    m_translations->cancel(TranslationManager::Channel::InPlace);
    m_inPlaceReply = nullptr;

    // Captured before the grab: it is the window the user is typing in. On
    // Wayland (and when X11 focus is PointerRoot/None) there is no handle; the
    // grabber reads the manually copied clipboard and the corrected text goes
    // to the clipboard instead of being pasted.
    const quintptr target = Platform::foregroundWindow();

    m_grabber->grab([this, target](const QString &text) {
        if (text.isEmpty()) {
            showProofreadingMessage(tr("Nothing is selected."));
            return;
        }

        const AppSettings settings = m_settings ? m_settings->current() : AppSettings{};
        const ProofreadingRequest request{text, settings.proofreading.language,
                                          settings.proofreading.categories};

        ProofreadingReply *reply =
            m_proofreading->check(request, ProofreadingManager::Channel::InPlace);
        reply->setParent(this); // freed with the controller if still pending at exit
        m_replaceCheck = reply;

        connect(reply, &ProofreadingReply::finished, this, [this, reply, target, text] {
            reply->deleteLater();
            // deleteLater() keeps the object alive for this comparison; a
            // cancelled reply must never paste its text.
            if (reply != m_replaceCheck)
                return;
            m_replaceCheck = nullptr;

            const ProofreadingResult result = reply->result();
            if (result.error == TranslationError::Cancelled)
                return;
            if (!result.ok()) {
                showProofreadingMessage(ProofreadingErrorText::forResult(result));
                return;
            }

            const QString corrected = ProofreadingText::corrected(text, result.issues);
            if (result.issues.isEmpty() || corrected == text) {
                // Nothing was applicable: keep the selection and the clipboard.
                showProofreadingMessage(tr("No issues found in the selection."));
                return;
            }

            if (target == 0) {
                // No window handle: Wayland, or X11 focus is PointerRoot/None.
                QGuiApplication::clipboard()->setText(corrected);
                showProofreadingMessage(
                    tr("Could not paste automatically; the corrected text is on the clipboard."));
                return;
            }
            if (!Platform::isForegroundWindow(target)) {
                // Do not paste into whatever window happened to become active
                // while the check was running.
                QGuiApplication::clipboard()->setText(corrected);
                showProofreadingMessage(tr("The active window changed; the corrected text was "
                                           "copied to the clipboard."));
                return;
            }
            if (Platform::isHerdrWindow(target)) {
                // A paste would land next to the original instead of replacing it.
                QGuiApplication::clipboard()->setText(corrected);
                showProofreadingMessage(tr("The selected text cannot be replaced in a terminal; "
                                           "the corrected text is on the clipboard."));
                return;
            }

            pasteText(corrected);
        });
    });
}

ProofreadingPopupWindow *AppController::ensureProofreadingPopup()
{
    if (m_proofreadingPopup)
        return m_proofreadingPopup.get();

    m_proofreadingPopup = std::make_unique<ProofreadingPopupWindow>();

    connect(m_proofreadingPopup.get(), &ProofreadingPopupWindow::replaceRequested, this, [this] {
        if (!m_hasInPlaceCheckResult || !m_proofreadingPopup)
            return;
        const QString corrected = m_proofreadCorrected;
        const quintptr target = m_proofreadTarget;
        // Stop watching and hide before the paste: a visible popup would be
        // withdrawn by the focus loss caused by the paste itself.
        closeProofreadingPopup();

        if (target == 0) {
            // No window handle: Wayland, or X11 focus is PointerRoot/None.
            QGuiApplication::clipboard()->setText(corrected);
            showProofreadingMessage(
                tr("Could not paste automatically; the corrected text is on the clipboard."));
            return;
        }
        if (!Platform::isForegroundWindow(target)) {
            // Do not paste into whatever window happened to become active
            // while the check was running.
            QGuiApplication::clipboard()->setText(corrected);
            showProofreadingMessage(tr("The active window changed; the corrected text was "
                                       "copied to the clipboard."));
            return;
        }
        if (Platform::isHerdrWindow(target)) {
            // A paste would land next to the original instead of replacing it.
            QGuiApplication::clipboard()->setText(corrected);
            showProofreadingMessage(tr("The selected text cannot be replaced in a terminal; "
                                       "the corrected text is on the clipboard."));
            return;
        }

        pasteText(corrected);
    });
    connect(m_proofreadingPopup.get(), &ProofreadingPopupWindow::copyRequested, this, [this] {
        if (!m_hasInPlaceCheckResult || !m_proofreadingPopup)
            return;
        const QString corrected = m_proofreadCorrected;
        closeProofreadingPopup();
        QGuiApplication::clipboard()->setText(corrected);
        showProofreadingMessage(tr("Corrected text copied to the clipboard"));
    });
    connect(m_proofreadingPopup.get(), &ProofreadingPopupWindow::closed, this, [this] {
        if (m_closingProofreadPopup)
            return;
        // The user cancelled: the answer of the pending check is no longer
        // wanted and nothing may be pasted.
        closeProofreadingPopup();
    });
    return m_proofreadingPopup.get();
}

void AppController::closeProofreadingPopup()
{
    stopProofreadingFocusWatch();
    hideProofreadingPopup();
    if (m_proofreading)
        m_proofreading->cancel(ProofreadingManager::Channel::InPlace);
    resetProofreadingCheck();
}

void AppController::hideProofreadingPopup()
{
    if (!m_proofreadingPopup || !m_proofreadingPopup->isVisible())
        return;
    // hide() emits closed() synchronously; that handler must not cancel the
    // check this flow is already handling.
    m_closingProofreadPopup = true;
    m_proofreadingPopup->hide();
    m_closingProofreadPopup = false;
}

void AppController::resetProofreadingCheck()
{
    m_inPlaceCheck = nullptr;
    m_proofreadCorrected.clear();
    m_hasInPlaceCheckResult = false;
    m_proofreadTarget = 0;
}

void AppController::startProofreadingFocusWatch()
{
    // Without a window handle (Wayland, or X11 focus is PointerRoot/None)
    // there is nothing to compare; the confirmation falls back to the
    // clipboard.
    if (m_proofreadTarget == 0)
        return;

    if (!m_proofreadFocusTimer) {
        m_proofreadFocusTimer = new QTimer(this);
        m_proofreadFocusTimer->setInterval(400);
        connect(m_proofreadFocusTimer, &QTimer::timeout, this, [this] {
            if (!m_proofreadingPopup || !m_proofreadingPopup->isVisible()
                || m_proofreadTarget == 0) {
                stopProofreadingFocusWatch();
                return;
            }
            if (Platform::isForegroundWindow(m_proofreadTarget))
                return;
            // The user moved to another window: pasting would type into the
            // wrong place, so withdraw the confirmation and leave the text.
            qCDebug(lcApp) << "Proofreading cancelled: the target window lost the foreground";
            closeProofreadingPopup();
        });
    }
    m_proofreadFocusTimer->start();
}

void AppController::stopProofreadingFocusWatch()
{
    if (m_proofreadFocusTimer)
        m_proofreadFocusTimer->stop();
}

void AppController::showProofreadingMessage(const QString &message)
{
    qCDebug(lcApp) << "Proofread selection:" << message;
    if (m_tray) {
        m_tray->showMessage(tr("Check the selection"), message);
        return;
    }
    showNonModalMessage(m_mainWindow.get(), tr("Check the selection"), message,
                        QMessageBox::Information);
}

void AppController::pasteText(const QString &text)
{
    QClipboard *clipboard = QGuiApplication::clipboard();

    // Restore a previous pending snapshot before taking a new one.
    if (m_pasteSnapshot)
        restoreClipboardAfterPaste();

    const bool restore =
        !m_settings || m_settings->current().general.restoreClipboard;
    if (restore)
        m_pasteSnapshot = snapshotClipboard();

    auto data = std::make_unique<QMimeData>();
    data->setText(text);
    // Keep the synthetic paste out of clipboard history where Windows allows
    // it; the target application still receives normal text on Ctrl+V.
    data->setData(QStringLiteral("ExcludeClipboardContentFromMonitorProcessing"),
                  QByteArray(1, '\0'));
    data->setData(QStringLiteral("CanIncludeInClipboardHistory"), QByteArray(4, '\0'));
    clipboard->setMimeData(data.release());

    if (!Platform::sendPasteShortcut()) {
        // Leave the translation on the clipboard so it can be pasted by hand.
        m_pasteSnapshot.reset();
        qCWarning(lcApp) << "Translate-and-replace: SendInput failed";
        showInPlaceMessage(
            tr("Could not paste automatically; the translation is on the clipboard."));
        return;
    }

    if (m_pasteSnapshot)
        QTimer::singleShot(500, this, &AppController::restoreClipboardAfterPaste);
}

void AppController::restoreClipboardAfterPaste()
{
    if (!m_pasteSnapshot)
        return;

    m_pasteSnapshot->setData(QStringLiteral("ExcludeClipboardContentFromMonitorProcessing"),
                             QByteArray(1, '\0'));
    QByteArray noHistory(4, '\0');
    m_pasteSnapshot->setData(QStringLiteral("CanIncludeInClipboardHistory"), noHistory);
    QGuiApplication::clipboard()->setMimeData(m_pasteSnapshot.release());
}

void AppController::showInPlaceMessage(const QString &message)
{
    qCDebug(lcApp) << "Translate-and-replace:" << message;
    if (m_tray) {
        m_tray->showMessage(tr("Translate and replace"), message);
        return;
    }
    showNonModalMessage(m_mainWindow.get(), tr("Translate and replace"), message,
                        QMessageBox::Information);
}

void AppController::finishInPlaceCommand()
{
    if (!m_showMainWindowAfterInPlace)
        return;
    m_showMainWindowAfterInPlace = false;
    showMainWindow();
}

void AppController::showTrayUnavailableWarning()
{
    showNonModalMessage(
        m_mainWindow.get(), tr("System tray unavailable"),
        tr("The system tray is not available, so the application cannot stay in the background. "
           "Closing the window quits the application."),
        QMessageBox::Warning);
}

std::unique_ptr<QMimeData> AppController::snapshotClipboard() const
{
    auto copy = std::make_unique<QMimeData>();
    const QMimeData *source = QGuiApplication::clipboard()->mimeData();
    if (!source)
        return copy;

    const QStringList formats = source->formats();
    for (const QString &format : formats)
        copy->setData(format, source->data(format));
    return copy;
}

void AppController::openPopupInMainWindow(const TranslationRequest &request,
                                          const TranslationResult &result)
{
    m_mainWindow->showTranslation(request, result);
    showMainWindow();
}

void AppController::showMainWindow()
{
    m_mainWindow->showAndActivate();
}

void AppController::toggleMainWindow()
{
    if (m_mainWindow->isVisible() && !m_mainWindow->isMinimized())
        m_mainWindow->hide();
    else
        showMainWindow();
}

void AppController::quit()
{
    prepareForQuit();
    QApplication::quit();
}

void AppController::prepareForQuit()
{
    if (m_quitting)
        return;
    m_quitting = true;

    if (m_settings && m_mainWindow) {
        AppSettings settings = m_settings->current();
        settings.mainWindow.geometry = m_mainWindow->saveGeometry();
        settings.mainWindow.state = m_mainWindow->saveState();
        m_settings->save(settings);
    }

    if (m_pasteSnapshot)
        restoreClipboardAfterPaste();

    if (m_hotkeys)
        m_hotkeys->unregisterAll();
    if (m_grabber)
        m_grabber->cancel();
    if (m_translations)
        m_translations->cancelAll();
    if (m_proofreading)
        m_proofreading->cancelAll();
    closeProofreadingPopup();
    if (m_popup)
        m_popup->hide();
    if (m_proofreadingWindow)
        m_proofreadingWindow->hide();
    if (m_mainWindow)
        m_mainWindow->setCloseHidesToTray(false);
}
