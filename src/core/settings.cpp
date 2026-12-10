#include "core/settings.h"

#include "core/apppaths.h"
#include "core/languages.h"
#include "core/uilanguages.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSettings>
#include <QUrl>

#include <utility>

Q_LOGGING_CATEGORY(lcSettings, "qtranslate.settings", QtWarningMsg)

namespace {

constexpr int kDefaultMaxLength = 20000;
constexpr int kMinMaxLength = 100;
constexpr int kMaxMaxLength = 100000;
constexpr int kDefaultDelayMs = 700;
constexpr int kMaxDelayMs = 60000;
constexpr int kDefaultTimeoutMs = 10000;
constexpr int kMinTimeoutMs = 1000;
constexpr int kMaxTimeoutMs = 120000;
constexpr int kDefaultPopupWidth = 460;
constexpr int kDefaultPopupHeight = 260;
constexpr int kMinPopupWidth = 320;
constexpr int kMaxPopupWidth = 800;
constexpr int kMinPopupHeight = 160;
constexpr int kMaxPopupHeight = 1200;

int boundedInt(const QVariant &value, int fallback, int minimum, int maximum)
{
    bool ok = false;
    const int number = value.toInt(&ok);
    if (!ok || number < minimum || number > maximum)
        return fallback;
    return number;
}

QString choice(const QString &value, const QString &fallback,
               std::initializer_list<const char *> allowed)
{
    for (const char *item : allowed) {
        if (value == QLatin1String(item))
            return value;
    }
    return fallback;
}

QKeySequence readKeySequence(const QSettings &settings, const QString &key,
                             const QKeySequence &fallback)
{
    const QString text = settings.value(key, fallback.toString(QKeySequence::PortableText))
                             .toString();
    if (text.isEmpty())
        return {}; // explicitly unassigned
    const QKeySequence sequence =
        QKeySequence::fromString(text, QKeySequence::PortableText);
    if (sequence.isEmpty() || sequence.toString(QKeySequence::PortableText).isEmpty())
        return fallback;
    return sequence;
}

QString readSecret(const QSettings &settings, const QString &key, const SecretCodec &codec)
{
    const QString stored = settings.value(key).toString();
    if (stored.isEmpty() || !codec.unprotect)
        return {};
    return codec.unprotect(QByteArray::fromBase64(stored.toLatin1()));
}

void writeSecret(QSettings &settings, const QString &key, const QString &value,
                 const QString &oldValue, const SecretCodec &codec)
{
    if (value.isEmpty()) {
        // A secret that failed to load (for example, the keyring was
        // unavailable) is empty in memory while the file still holds a token
        // the backend can use. Do not delete that token on an automatic save
        // at exit, or the secret would be lost even after the keyring
        // recovers. An explicit removal follows a successful load, so oldValue
        // is non-empty then.
        const QString storedText = settings.value(key).toString();
        if (!storedText.isEmpty() && oldValue.isEmpty() && codec.canReuse
            && codec.canReuse(QByteArray::fromBase64(storedText.toLatin1()))) {
            return;
        }
        settings.remove(key);
        return;
    }
    // Never rewrite an unchanged secret that the current backend can still
    // use: re-encrypting would rewrite the keyring entry, and a transient
    // outage must not downgrade an encrypted token to the plaintext fallback.
    // A token the backend cannot use (for example an f: file after the keyring
    // became available) is protected again and migrated.
    const QString storedText = settings.value(key).toString();
    if (value == oldValue && !storedText.isEmpty()) {
        if (!codec.canReuse)
            return;
        if (codec.canReuse(QByteArray::fromBase64(storedText.toLatin1())))
            return;
    }
    if (!codec.protect) {
        qCWarning(lcSettings) << "No secret codec; not storing" << key;
        settings.remove(key);
        return;
    }

    const QByteArray protectedData = codec.protect(value);
    if (protectedData.isEmpty()) {
        qCWarning(lcSettings) << "Could not protect secret" << key;
        settings.remove(key);
        return;
    }
    settings.setValue(key, QString::fromLatin1(protectedData.toBase64()));
}

bool sameDirectory(const QString &filePath, const QString &directory)
{
    const QString fileDir = QDir::cleanPath(QFileInfo(filePath).absolutePath());
    const QString dir = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    return fileDir.compare(dir, Qt::CaseInsensitive) == 0;
}

void normalize(AppSettings &settings)
{
    const AppSettings defaults;

    settings.settingsVersion = AppSettings::kCurrentVersion;

    if (settings.general.uiLanguage.isEmpty()) {
        settings.general.uiLanguage = defaults.general.uiLanguage;
    } else if (settings.general.uiLanguage != QStringLiteral("system")) {
        const QString canonical = UiLanguages::canonical(settings.general.uiLanguage);
        settings.general.uiLanguage =
            canonical.isEmpty() ? defaults.general.uiLanguage : canonical;
    }

    settings.translation.service =
        settings.translation.service.isEmpty() ? defaults.translation.service
                                               : settings.translation.service;
    settings.translation.sourceLang =
        settings.translation.sourceLang.isEmpty() ? defaults.translation.sourceLang
                                                  : settings.translation.sourceLang;
    if (settings.translation.primaryLang.isEmpty())
        settings.translation.primaryLang = defaults.translation.primaryLang;
    if (settings.translation.secondaryLang.isEmpty()
        || settings.translation.secondaryLang == settings.translation.primaryLang) {
        settings.translation.secondaryLang =
            settings.translation.primaryLang == QStringLiteral("en")
            ? QStringLiteral("ru")
            : defaults.translation.secondaryLang;
    }
    settings.translation.maxLength =
        boundedInt(settings.translation.maxLength, kDefaultMaxLength, kMinMaxLength,
                   kMaxMaxLength);
    settings.translation.autoTranslateDelayMs =
        boundedInt(settings.translation.autoTranslateDelayMs, kDefaultDelayMs, 0, kMaxDelayMs);

    // The fallback id comes from a configuration file, so the warning is fixed
    // and never echoes the typed value. An empty value is valid: no fallback.
    const QString fallback = settings.translation.fallbackService.trimmed().toLower();
    if (fallback.isEmpty()) {
        settings.translation.fallbackService.clear();
    } else if (!fallbackServiceIds().contains(fallback)) {
        qCWarning(lcSettings)
            << "Fallback service is not supported; using none";
        settings.translation.fallbackService.clear();
    } else {
        settings.translation.fallbackService = fallback;
    }

    settings.google.mode =
        choice(settings.google.mode, defaults.google.mode, {"free", "cloud"});
    settings.deepl.mode =
        choice(settings.deepl.mode, defaults.deepl.mode, {"api", "free-web"});
    settings.deepl.englishVariant =
        choice(settings.deepl.englishVariant, defaults.deepl.englishVariant,
               {"EN-US", "EN-GB"});

    // Older builds exposed the unofficial web endpoint as a separate
    // "deepl-web" service. Keep the setting working while showing one DeepL
    // entry in the service list.
    if (settings.translation.service == QStringLiteral("deepl-web")) {
        settings.translation.service = QStringLiteral("deepl");
        settings.deepl.mode = QStringLiteral("free-web");
    }

    // The instance is user input and may contain credentials, so the warning
    // is fixed and never echoes the typed value. A trailing slash or a
    // case-only scheme/host change is a silent canonicalization.
    if (!isValidMozhiInstance(settings.mozhi.instance)) {
        qCWarning(lcSettings) << "Mozhi instance is not a base http(s) URL; using the default";
        settings.mozhi.instance = defaults.mozhi.instance;
    } else {
        settings.mozhi.instance = normalizedMozhiInstance(settings.mozhi.instance);
    }
    if (!mozhiEngineIds().contains(settings.mozhi.engine.trimmed().toLower())) {
        qCWarning(lcSettings) << "Mozhi engine is not supported; using the default";
        settings.mozhi.engine = defaults.mozhi.engine;
    } else {
        settings.mozhi.engine = normalizedMozhiEngine(settings.mozhi.engine);
    }

    // The base URL is user input and may contain credentials, so the warning is
    // fixed and never echoes the typed value. An empty value is valid and means
    // "not configured": the service then reports configurationError().
    const QString libreTranslateBaseUrl = settings.libretranslate.baseUrl.trimmed();
    if (libreTranslateBaseUrl.isEmpty()) {
        settings.libretranslate.baseUrl.clear();
    } else if (!isValidServiceBaseUrl(libreTranslateBaseUrl)) {
        qCWarning(lcSettings)
            << "LibreTranslate base URL is not a base http(s) URL; the service stays unconfigured";
        settings.libretranslate.baseUrl.clear();
    } else {
        settings.libretranslate.baseUrl = normalizedServiceBaseUrl(libreTranslateBaseUrl);
    }

    // The proofreading values come from a configuration file, so the warnings
    // are fixed and never echo the typed value.
    const QString provider = settings.proofreading.provider.trimmed().toLower();
    if (!proofreadingProviderIds().contains(provider)) {
        qCWarning(lcSettings) << "Proofreading provider is not supported; using the default";
        settings.proofreading.provider = defaults.proofreading.provider;
    } else {
        settings.proofreading.provider = provider;
    }

    const QString language = settings.proofreading.language.trimmed();
    if (language != Languages::autoCode() && !Languages::isKnown(language)) {
        qCWarning(lcSettings) << "Proofreading language is not known; using auto";
        settings.proofreading.language = defaults.proofreading.language;
    } else {
        settings.proofreading.language = language;
    }

    const QString endpoint = settings.proofreading.endpoint.trimmed();
    if (endpoint.isEmpty()) {
        settings.proofreading.endpoint.clear();
    } else if (!isValidProofreadingEndpoint(endpoint)) {
        qCWarning(lcSettings)
            << "Proofreading endpoint is not an absolute http(s) URL; using the provider default";
        settings.proofreading.endpoint.clear();
    } else {
        settings.proofreading.endpoint = normalizedProofreadingEndpoint(endpoint);
    }

    // An empty list means all categories, so a hand-edited `categories=` cannot
    // silently disable checking. Unknown ids are dropped and the known ones are
    // stored in the canonical order.
    const QStringList knownCategories = proofreadingCategoryIds();
    QStringList categories;
    for (const QString &item : settings.proofreading.categories) {
        for (const QString &part : item.split(QLatin1Char(','))) {
            const QString id = part.trimmed().toLower();
            if (knownCategories.contains(id) && !categories.contains(id))
                categories << id;
        }
    }
    if (categories.isEmpty()) {
        qCWarning(lcSettings) << "Proofreading categories are empty or unknown; using all";
        categories = knownCategories;
    } else {
        QStringList ordered;
        for (const QString &id : knownCategories) {
            if (categories.contains(id))
                ordered << id;
        }
        categories = ordered;
    }
    settings.proofreading.categories = categories;

    settings.network.proxyMode =
        choice(settings.network.proxyMode, defaults.network.proxyMode,
               {"none", "system", "manual"});
    settings.network.proxyType =
        choice(settings.network.proxyType, defaults.network.proxyType, {"http", "socks5"});
    settings.network.proxyPort =
        boundedInt(settings.network.proxyPort, 0, 0, 65535);
    settings.network.timeoutMs =
        boundedInt(settings.network.timeoutMs, kDefaultTimeoutMs, kMinTimeoutMs,
                   kMaxTimeoutMs);

    settings.popup.width =
        boundedInt(settings.popup.width, kDefaultPopupWidth, kMinPopupWidth, kMaxPopupWidth);
    settings.popup.height =
        boundedInt(settings.popup.height, kDefaultPopupHeight, kMinPopupHeight,
                   kMaxPopupHeight);
}

} // namespace

AppSettings::AppSettings()
{
    hotkeys.popup = QKeySequence(Qt::CTRL | Qt::Key_Q);
    hotkeys.replaceSelection = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Q);
    hotkeys.mainWindow = QKeySequence(Qt::CTRL | Qt::Key_W);

    translation.primaryLang = Languages::systemLanguage();
    translation.secondaryLang = translation.primaryLang == QStringLiteral("en")
        ? QStringLiteral("ru")
        : QStringLiteral("en");

    // A member initializer cannot call a helper, so the explicit four are set
    // here; a fresh AppSettings and a loaded file then agree.
    proofreading.categories = proofreadingCategoryIds();
}

QStringList mozhiEngineIds()
{
    return {
        QStringLiteral("google"),        QStringLiteral("deepl"),
        QStringLiteral("duckduckgo"),    QStringLiteral("libretranslate"),
        QStringLiteral("mymemory"),      QStringLiteral("reverso"),
        QStringLiteral("yandex"),
    };
}

QStringList fallbackServiceIds()
{
    // Provider order, restricted to the no-key web endpoints: keep in sync
    // with the Services page and AppController::createTranslation().
    return {
        QStringLiteral("yandex-web"), QStringLiteral("bing-web"),
        QStringLiteral("mymemory"),   QStringLiteral("mozhi"),
        QStringLiteral("reverso"),    QStringLiteral("duckduckgo"),
        QStringLiteral("libretranslate"),
    };
}

QStringList proofreadingProviderIds()
{
    return {QStringLiteral("languagetool"), QStringLiteral("llm")};
}

QStringList proofreadingCategoryIds()
{
    return {
        QStringLiteral("spelling"),
        QStringLiteral("grammar"),
        QStringLiteral("punctuation"),
        QStringLiteral("style"),
    };
}

bool isValidServiceBaseUrl(const QString &url)
{
    const QString text = url.trimmed();
    if (text.isEmpty())
        return false;
    // Not fromUserInput(): a bare host or malformed text must not be guessed
    // into an http URL and silently sent somewhere the user did not confirm.
    const QUrl value(text, QUrl::StrictMode);
    return value.isValid()
        && (value.scheme() == QLatin1String("http")
            || value.scheme() == QLatin1String("https"))
        && !value.host().isEmpty() && value.userInfo().isEmpty() && !value.hasQuery()
        && !value.hasFragment();
}

QString normalizedServiceBaseUrl(const QString &url)
{
    if (!isValidServiceBaseUrl(url))
        return {};
    QString text = QUrl(url.trimmed(), QUrl::StrictMode).toString(QUrl::FullyEncoded);
    while (text.endsWith(QLatin1Char('/')))
        text.chop(1);
    return text;
}

bool isValidMozhiInstance(const QString &instance)
{
    return isValidServiceBaseUrl(instance);
}

QString normalizedMozhiInstance(const QString &instance)
{
    const QString normalized = normalizedServiceBaseUrl(instance);
    return normalized.isEmpty() ? MozhiSettings{}.instance : normalized;
}

QString normalizedMozhiEngine(const QString &engine)
{
    const QString id = engine.trimmed().toLower();
    if (mozhiEngineIds().contains(id))
        return id;
    return MozhiSettings{}.engine;
}

bool isValidProofreadingEndpoint(const QString &endpoint)
{
    const QString text = endpoint.trimmed();
    if (text.isEmpty())
        return true;
    // Not fromUserInput(): a bare host or malformed text must not be guessed
    // into an http URL and silently sent somewhere the user did not confirm.
    const QUrl url(text, QUrl::StrictMode);
    return url.isValid()
        && (url.scheme() == QLatin1String("http")
            || url.scheme() == QLatin1String("https"))
        && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasQuery()
        && !url.hasFragment();
}

QString normalizedProofreadingEndpoint(const QString &endpoint)
{
    const QString text = endpoint.trimmed();
    if (text.isEmpty() || !isValidProofreadingEndpoint(text))
        return {};
    return QUrl(text, QUrl::StrictMode).toString(QUrl::FullyEncoded);
}

SettingsStore::SettingsStore(QObject *parent)
    : SettingsStore(QString(), SecretCodec{}, parent)
{
}

SettingsStore::SettingsStore(const QString &filePath, const SecretCodec &codec, QObject *parent)
    : QObject(parent)
    , m_filePath(filePath)
    , m_codec(codec)
{
    const QString applicationDir =
        QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QString();
    QString appDataDir = AppPaths::configDirectory();
    if (appDataDir.isEmpty())
        appDataDir = QDir::home().filePath(QStringLiteral(".qtranslate"));

    if (m_filePath.isEmpty())
        m_filePath = defaultFilePath(applicationDir, appDataDir);

    m_portable = !applicationDir.isEmpty()
        && QFileInfo(m_filePath).fileName() == QStringLiteral("qtranslate.ini")
        && sameDirectory(m_filePath, applicationDir);
}

SettingsStore::~SettingsStore() = default;

QString SettingsStore::defaultFilePath(const QString &applicationDir, const QString &appDataDir)
{
    if (!applicationDir.isEmpty()) {
        const QString portable =
            QDir(applicationDir).filePath(QStringLiteral("qtranslate.ini"));
        if (QFileInfo::exists(portable))
            return QDir::cleanPath(portable);
    }
    return QDir::cleanPath(QDir(appDataDir).filePath(QStringLiteral("qtranslate.ini")));
}

void SettingsStore::load()
{
    AppSettings loaded;

    if (m_filePath.isEmpty()) {
        m_current = loaded;
        return;
    }

    QSettings settings(m_filePath, QSettings::IniFormat);
    if (settings.status() != QSettings::NoError) {
        qCWarning(lcSettings) << "Cannot read settings" << m_filePath
                              << "status" << int(settings.status());
        m_current = loaded;
        return;
    }

    const int version = settings.value(QStringLiteral("settingsVersion"),
                                       AppSettings::kCurrentVersion)
                            .toInt();
    if (version > AppSettings::kCurrentVersion) {
        qCWarning(lcSettings) << "Settings version" << version
                              << "is newer than supported; using defaults";
        m_current = loaded;
        return;
    }

    settings.beginGroup(QStringLiteral("app"));
    loaded.general.autostart =
        settings.value(QStringLiteral("autostart"), loaded.general.autostart).toBool();
    loaded.general.startMinimized =
        settings.value(QStringLiteral("startMinimized"), loaded.general.startMinimized).toBool();
    loaded.general.uiLanguage =
        settings.value(QStringLiteral("uiLanguage"), loaded.general.uiLanguage).toString();
    loaded.general.restoreClipboard =
        settings.value(QStringLiteral("restoreClipboard"), loaded.general.restoreClipboard)
            .toBool();
    loaded.general.herdrCopyWithShift =
        settings.value(QStringLiteral("herdrCopyWithShift"), loaded.general.herdrCopyWithShift)
            .toBool();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("hotkeys"));
    loaded.hotkeys.popup = readKeySequence(settings, QStringLiteral("popup"),
                                           loaded.hotkeys.popup);
    loaded.hotkeys.replaceSelection =
        readKeySequence(settings, QStringLiteral("replaceSelection"),
                        loaded.hotkeys.replaceSelection);
    loaded.hotkeys.mainWindow = readKeySequence(settings, QStringLiteral("mainWindow"),
                                                loaded.hotkeys.mainWindow);
    loaded.hotkeys.showMainWindow = readKeySequence(settings, QStringLiteral("showMainWindow"),
                                                    loaded.hotkeys.showMainWindow);
    loaded.hotkeys.pauseInFullscreen =
        settings.value(QStringLiteral("pauseInFullscreen"), loaded.hotkeys.pauseInFullscreen)
            .toBool();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("translation"));
    loaded.translation.service =
        settings.value(QStringLiteral("service"), loaded.translation.service).toString();
    loaded.translation.sourceLang =
        settings.value(QStringLiteral("sourceLang"), loaded.translation.sourceLang).toString();
    loaded.translation.primaryLang =
        settings.value(QStringLiteral("primaryLang"), loaded.translation.primaryLang).toString();
    loaded.translation.secondaryLang =
        settings.value(QStringLiteral("secondaryLang"), loaded.translation.secondaryLang)
            .toString();
    loaded.translation.maxLength =
        settings.value(QStringLiteral("maxLength"), loaded.translation.maxLength).toInt();
    loaded.translation.autoTranslateDelayMs =
        settings.value(QStringLiteral("autoTranslateDelayMs"),
                       loaded.translation.autoTranslateDelayMs)
            .toInt();
    loaded.translation.fallbackService =
        settings.value(QStringLiteral("fallbackService"), QString()).toString();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("google"));
    loaded.google.mode =
        settings.value(QStringLiteral("mode"), loaded.google.mode).toString();
    loaded.google.apiKey = readSecret(settings, QStringLiteral("apiKey"), m_codec);
    settings.endGroup();

    settings.beginGroup(QStringLiteral("deepl"));
    loaded.deepl.mode =
        settings.value(QStringLiteral("mode"), loaded.deepl.mode).toString();
    loaded.deepl.apiKey = readSecret(settings, QStringLiteral("apiKey"), m_codec);
    loaded.deepl.englishVariant =
        settings.value(QStringLiteral("englishVariant"), loaded.deepl.englishVariant)
            .toString();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("mozhi"));
    loaded.mozhi.instance =
        settings.value(QStringLiteral("instance"), loaded.mozhi.instance).toString();
    loaded.mozhi.engine =
        settings.value(QStringLiteral("engine"), loaded.mozhi.engine).toString();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("libretranslate"));
    loaded.libretranslate.baseUrl =
        settings.value(QStringLiteral("baseUrl"), loaded.libretranslate.baseUrl).toString();
    loaded.libretranslate.apiKey = readSecret(settings, QStringLiteral("apiKey"), m_codec);
    settings.endGroup();

    settings.beginGroup(QStringLiteral("llm"));
    loaded.llm.baseUrl =
        settings.value(QStringLiteral("baseUrl"), loaded.llm.baseUrl).toString();
    loaded.llm.apiKey =
        readSecret(settings, QStringLiteral("apiKey"), m_codec);
    loaded.llm.model =
        settings.value(QStringLiteral("model"), loaded.llm.model).toString();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("proofreading"));
    loaded.proofreading.enabled =
        settings.value(QStringLiteral("enabled"), loaded.proofreading.enabled).toBool();
    loaded.proofreading.provider =
        settings.value(QStringLiteral("provider"), loaded.proofreading.provider).toString();
    loaded.proofreading.language =
        settings.value(QStringLiteral("language"), loaded.proofreading.language).toString();
    loaded.proofreading.endpoint =
        settings.value(QStringLiteral("endpoint"), loaded.proofreading.endpoint).toString();
    loaded.proofreading.categories =
        settings.value(QStringLiteral("categories"), loaded.proofreading.categories)
            .toStringList();
    loaded.proofreading.hotkey =
        readKeySequence(settings, QStringLiteral("hotkey"), loaded.proofreading.hotkey);
    loaded.proofreading.replaceHotkey = readKeySequence(
        settings, QStringLiteral("replaceHotkey"), loaded.proofreading.replaceHotkey);
    settings.endGroup();

    settings.beginGroup(QStringLiteral("network"));
    loaded.network.proxyMode =
        settings.value(QStringLiteral("proxyMode"), loaded.network.proxyMode).toString();
    loaded.network.proxyType =
        settings.value(QStringLiteral("proxyType"), loaded.network.proxyType).toString();
    loaded.network.proxyHost =
        settings.value(QStringLiteral("proxyHost"), loaded.network.proxyHost).toString();
    loaded.network.proxyPort =
        settings.value(QStringLiteral("proxyPort"), loaded.network.proxyPort).toInt();
    loaded.network.proxyAuth =
        settings.value(QStringLiteral("proxyAuth"), loaded.network.proxyAuth).toBool();
    loaded.network.proxyUser =
        settings.value(QStringLiteral("proxyUser"), loaded.network.proxyUser).toString();
    loaded.network.proxyPassword =
        readSecret(settings, QStringLiteral("proxyPassword"), m_codec);
    loaded.network.timeoutMs =
        settings.value(QStringLiteral("timeoutMs"), loaded.network.timeoutMs).toInt();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("popup"));
    loaded.popup.width =
        settings.value(QStringLiteral("width"), loaded.popup.width).toInt();
    loaded.popup.height =
        settings.value(QStringLiteral("height"), loaded.popup.height).toInt();
    loaded.popup.autoCloseOnFocusLoss =
        settings.value(QStringLiteral("autoCloseOnFocusLoss"),
                       loaded.popup.autoCloseOnFocusLoss)
            .toBool();
    settings.endGroup();

    settings.beginGroup(QStringLiteral("mainWindow"));
    loaded.mainWindow.geometry =
        settings.value(QStringLiteral("geometry"), loaded.mainWindow.geometry).toByteArray();
    loaded.mainWindow.state =
        settings.value(QStringLiteral("state"), loaded.mainWindow.state).toByteArray();
    settings.endGroup();

    if (settings.status() != QSettings::NoError) {
        qCWarning(lcSettings) << "Error while reading settings" << m_filePath;
        m_current = AppSettings{};
        return;
    }

    normalize(loaded);
    m_current = loaded;
}

void SettingsStore::save(const AppSettings &settings)
{
    AppSettings normalized = settings;
    normalize(normalized);

    const AppSettings old = m_current;

    if (m_filePath.isEmpty()) {
        qCWarning(lcSettings) << "Cannot save settings: no file path";
        m_current = normalized;
        emit changed(old, m_current);
        return;
    }

    const QFileInfo fileInfo(m_filePath);
    if (!QDir().mkpath(fileInfo.absolutePath())) {
        qCWarning(lcSettings) << "Cannot create settings directory" << fileInfo.absolutePath();
        m_current = normalized;
        emit changed(old, m_current);
        return;
    }

    QSettings out(m_filePath, QSettings::IniFormat);
    out.setValue(QStringLiteral("settingsVersion"), AppSettings::kCurrentVersion);

    out.beginGroup(QStringLiteral("app"));
    out.setValue(QStringLiteral("autostart"), normalized.general.autostart);
    out.setValue(QStringLiteral("startMinimized"), normalized.general.startMinimized);
    out.setValue(QStringLiteral("uiLanguage"), normalized.general.uiLanguage);
    out.setValue(QStringLiteral("restoreClipboard"), normalized.general.restoreClipboard);
    out.setValue(QStringLiteral("herdrCopyWithShift"), normalized.general.herdrCopyWithShift);
    out.endGroup();

    out.beginGroup(QStringLiteral("hotkeys"));
    out.setValue(QStringLiteral("popup"),
                 normalized.hotkeys.popup.toString(QKeySequence::PortableText));
    out.setValue(QStringLiteral("replaceSelection"),
                 normalized.hotkeys.replaceSelection.toString(QKeySequence::PortableText));
    out.setValue(QStringLiteral("mainWindow"),
                 normalized.hotkeys.mainWindow.toString(QKeySequence::PortableText));
    out.setValue(QStringLiteral("showMainWindow"),
                 normalized.hotkeys.showMainWindow.toString(QKeySequence::PortableText));
    out.setValue(QStringLiteral("pauseInFullscreen"), normalized.hotkeys.pauseInFullscreen);
    out.endGroup();

    out.beginGroup(QStringLiteral("translation"));
    out.setValue(QStringLiteral("service"), normalized.translation.service);
    out.setValue(QStringLiteral("sourceLang"), normalized.translation.sourceLang);
    out.setValue(QStringLiteral("primaryLang"), normalized.translation.primaryLang);
    out.setValue(QStringLiteral("secondaryLang"), normalized.translation.secondaryLang);
    out.setValue(QStringLiteral("maxLength"), normalized.translation.maxLength);
    out.setValue(QStringLiteral("autoTranslateDelayMs"),
                 normalized.translation.autoTranslateDelayMs);
    out.setValue(QStringLiteral("fallbackService"), normalized.translation.fallbackService);
    out.endGroup();

    out.beginGroup(QStringLiteral("google"));
    out.setValue(QStringLiteral("mode"), normalized.google.mode);
    writeSecret(out, QStringLiteral("apiKey"), normalized.google.apiKey,
                old.google.apiKey, m_codec);
    out.endGroup();

    out.beginGroup(QStringLiteral("deepl"));
    out.setValue(QStringLiteral("mode"), normalized.deepl.mode);
    writeSecret(out, QStringLiteral("apiKey"), normalized.deepl.apiKey,
                old.deepl.apiKey, m_codec);
    out.setValue(QStringLiteral("englishVariant"), normalized.deepl.englishVariant);
    out.endGroup();

    out.beginGroup(QStringLiteral("mozhi"));
    out.setValue(QStringLiteral("instance"), normalized.mozhi.instance);
    out.setValue(QStringLiteral("engine"), normalized.mozhi.engine);
    out.endGroup();

    out.beginGroup(QStringLiteral("libretranslate"));
    out.setValue(QStringLiteral("baseUrl"), normalized.libretranslate.baseUrl);
    writeSecret(out, QStringLiteral("apiKey"), normalized.libretranslate.apiKey,
                old.libretranslate.apiKey, m_codec);
    out.endGroup();

    out.beginGroup(QStringLiteral("llm"));
    out.setValue(QStringLiteral("baseUrl"), normalized.llm.baseUrl);
    writeSecret(out, QStringLiteral("apiKey"), normalized.llm.apiKey,
                old.llm.apiKey, m_codec);
    out.setValue(QStringLiteral("model"), normalized.llm.model);
    out.endGroup();

    out.beginGroup(QStringLiteral("proofreading"));
    out.setValue(QStringLiteral("enabled"), normalized.proofreading.enabled);
    out.setValue(QStringLiteral("provider"), normalized.proofreading.provider);
    out.setValue(QStringLiteral("language"), normalized.proofreading.language);
    out.setValue(QStringLiteral("endpoint"), normalized.proofreading.endpoint);
    out.setValue(QStringLiteral("categories"), normalized.proofreading.categories);
    out.setValue(QStringLiteral("hotkey"),
                 normalized.proofreading.hotkey.toString(QKeySequence::PortableText));
    out.setValue(QStringLiteral("replaceHotkey"),
                 normalized.proofreading.replaceHotkey.toString(QKeySequence::PortableText));
    out.endGroup();

    out.beginGroup(QStringLiteral("network"));
    out.setValue(QStringLiteral("proxyMode"), normalized.network.proxyMode);
    out.setValue(QStringLiteral("proxyType"), normalized.network.proxyType);
    out.setValue(QStringLiteral("proxyHost"), normalized.network.proxyHost);
    out.setValue(QStringLiteral("proxyPort"), normalized.network.proxyPort);
    out.setValue(QStringLiteral("proxyAuth"), normalized.network.proxyAuth);
    out.setValue(QStringLiteral("proxyUser"), normalized.network.proxyUser);
    writeSecret(out, QStringLiteral("proxyPassword"), normalized.network.proxyPassword,
                old.network.proxyPassword, m_codec);
    out.setValue(QStringLiteral("timeoutMs"), normalized.network.timeoutMs);
    out.endGroup();

    out.beginGroup(QStringLiteral("popup"));
    out.setValue(QStringLiteral("width"), normalized.popup.width);
    out.setValue(QStringLiteral("height"), normalized.popup.height);
    out.setValue(QStringLiteral("autoCloseOnFocusLoss"),
                 normalized.popup.autoCloseOnFocusLoss);
    out.endGroup();

    out.beginGroup(QStringLiteral("mainWindow"));
    out.setValue(QStringLiteral("geometry"), normalized.mainWindow.geometry);
    out.setValue(QStringLiteral("state"), normalized.mainWindow.state);
    out.endGroup();

    out.sync();
    if (out.status() != QSettings::NoError)
        qCWarning(lcSettings) << "Cannot write settings" << m_filePath
                              << "status" << int(out.status());

    m_current = normalized;
    emit changed(old, m_current);
}
