# qtranslate — architecture

This document describes the design of the qtranslate desktop translator: which modules it consists of,
how they are connected, and how the main scenarios flow. It is the reference document for the
implementation: if the code diverges from it, either fix the code or deliberately update the document.

The project is licensed under the GNU General Public License, version 3 or later
(GPL-3.0-or-later); [`LICENSE`](../LICENSE) holds the complete text.

---

## 1. Goals and requirements

### 1.1. Functional requirements

| # | Requirement |
|---|-------------|
| F1 | Starts minimized in the system tray; closing the window hides it to the tray instead of quitting the program. |
| F2 | Starts with Windows (enabled in settings). On autostart the program starts directly in the tray. |
| F3 | Translates text selected in any program via a global hotkey. |
| F4 | **Ctrl+Q** — translate the selected text in a popup window next to the cursor. |
| F5 | **Ctrl+Shift+Q** — translate the selected text and replace the selection in the active input field with it (no popup and no manual copying). |
| F6 | **Ctrl+W** — translate the selected text in the main window (the window opens and becomes active). |
| F7 | Hotkeys are configurable; Ctrl+Q / Ctrl+Shift+Q / Ctrl+W are the defaults. |
| F8 | Translation services: Google Translate and DeepL with api/free modes, an OpenAI-compatible provider; the active service is chosen in settings and in the tray. |
| F9 | Network requests can go through a proxy: HTTP (including for https requests, via `CONNECT`), SOCKS5 (with and without authentication), or the system proxy. |

### 1.2. Non-functional requirements

- **Fast.** Cold start under 300 ms until the tray icon appears. From hotkey press to the popup with a
  spinner — no more than 150 ms; after that the network determines the time.
- **Light.** One process, one GUI thread, no background services. Idle ~0% CPU and less than 30 MB of memory.
- **Unobtrusive.** The program must not spoil the user's clipboard and must not steal focus without
  an explicit user action.
- **Extensible.** A new translation service is added with one class without changing the rest of the code.
- **Testable.** Logic without UI and WinAPI (parsing service responses, languages, text splitting,
  settings) is covered by unit tests.

### 1.3. Technology stack

- C++17, Qt 6.5+ (Windows: Qt 6.12, MSVC 2022 x64; Linux: GCC 12.2 on Astra Linux and GCC 14.2 in
  trixie with Qt 6.10.2/6.8.2; Clang 16 is also clean), CMake ≥ 3.19.
- Qt modules: `Core`, `Gui`, `Widgets`, `Network`; `DBus` on Linux for the portal and the tray. Tests
  additionally use `Test`.
- Platforms: **Windows 10/11 x64** and **Linux x86_64 (0.14.0)**; macOS is not planned. Platform code
  is isolated (see §3.3 and §4.14) so the port does not touch the core.
- TLS: on Windows the stock Qt 6 Schannel backend (`qschannelbackend`), OpenSSL is not needed; on Linux
  the Qt OpenSSL backend is used.
- WinAPI (Windows only): `user32` (hotkeys, `SendInput`, clipboard), `crypt32` (DPAPI for secrets).

### 1.4. Platform matrix

| Component | Windows 10/11 x64 (0.14.0) | Linux x86_64 (0.14.0) |
|---|---|---|
| Build | MSVC 2022, Qt 6.12 | GCC/Clang, Qt 6.5+ (trixie 6.8.2, Astra 6.10.2), CMake |
| UI | Qt Widgets, tray | Qt Widgets, StatusNotifierItem/AppIndicator |
| Hotkeys | `RegisterHotKey` | X11 `XGrabKey`; Wayland — the `GlobalShortcuts` portal or CLI + desktop shortcuts |
| Selection capture | `SendInput` copy shortcut + clipboard | X11 XTest; Wayland — the user copies manually |
| Pasting the translation | `SendInput` Ctrl+V | X11 XTest; Wayland — not reliably available |
| Text checking | LanguageTool `v2/check` over HTTPS, opt-in, no credentials | the same LanguageTool HTTP service |
| Autostart | `Run` registry key | XDG autostart |
| Secrets | DPAPI | libsecret; a 0600 fallback file |
| Settings | `%APPDATA%\qtranslate` | `$XDG_CONFIG_HOME/qtranslate` |
| Packages | installer + portable zip | trixie `tar.gz`, native `.deb`, AppImage; native Astra `-astra.tar.gz` and `.deb` |

Windows-specific limitations (elevated windows, Win+V, DPI) do not apply on Linux; instead, Wayland
limitations appear (§4.14).

---

## 2. General scheme

```
                         ┌─────────────────────────────┐
                         │           main.cpp          │
                         │ QApplication, SingleInstance│
                         └──────────────┬──────────────┘
                                        │ creates
                                        ▼
┌───────────────────────────────────────────────────────────────────────────┐
│                               AppController                               │
│  wires modules and runs scenarios (Ctrl+Q, Ctrl+W, applying settings)     │
└──┬──────────┬──────────────┬───────────────┬─────────────┬────────────┬───┘
   │          │              │               │             │            │
   ▼          ▼              ▼               ▼             ▼            ▼
┌──────┐ ┌──────────┐ ┌─────────────┐ ┌──────────────┐ ┌────────┐ ┌──────────┐
│ UI   │ │ Hotkey   │ │ Selection   │ │ Translation  │ │Settings│ │Autostart │
│      │ │ Manager  │ │ Grabber     │ │ Manager      │ │ Store  │ │          │
│Tray  │ │(WinAPI)  │ │(WinAPI)     │ │ cache, langs,│ │ INI +  │ │(registry)│
│Main  │ └──────────┘ └─────────────┘ │ cancel       │ │ DPAPI  │ └──────────┘
│Popup │                              └──────┬───────┘ └────────┘
│Setts │                                     │ TranslationService (interface)
└──────┘                           ┌─────────┴──────────┐
                                   ▼                    ▼
                          ┌─────────────────┐  ┌─────────────────┐
                          │ GoogleTranslate │  │ DeepLService    │
                          │ Service         │  │                 │
                          └────────┬────────┘  └────────┬────────┘
                                   └─────────┬──────────┘
                                             ▼
                                  ┌─────────────────────┐
                                  │   NetworkManager    │
                                  │QNetworkAccessManager│
                                  │ + proxy, timeouts   │
                                  └─────────────────────┘
```

Dependency rules (top to bottom, no reverse dependencies):

The checking mode is a parallel branch of the same shape:

```
AppController ──► ProofreadingManager ──► ProofreadingService (interface)
                        │                          │
                        │ Window / InPlace         ▼
                        ▼                 LanguageToolService ──► NetworkManager
       ProofreadingWindow / ProofreadingPopupWindow
```

`ProofreadingManager` owns the service registry and the two request channels, and returns
`ProofreadingReply` objects; the UI never talks to the HTTP service directly.

1. `ui/` knows about `core/` (types, languages) but not about services, network, or WinAPI.
2. `services/` know about `core/` and `net/` but not about the UI.
3. `platform/` knows nothing but Qt.
4. Only `AppController` knows all modules at once. Modules communicate through it via signals/slots.

### 2.1. Thread model

Everything runs in **one GUI thread**. Qt networking is asynchronous (`QNetworkReply`), clipboard waiting
uses a `QTimer`, so extra threads are not needed. No operation may block the event loop: no
`waitForFinished`, `QEventLoop::exec()` inside handlers, or `Sleep()`.

---

## 3. Source structure

### 3.1. Directory tree

```
qtranslate/
├── CMakeLists.txt
├── .github/
│   └── workflows/build.yml     build, tests, packaging and release
├── debian/                     native source package (3.0 (native), dh)
│   ├── control                 source and binary metadata, Build-Depends
│   ├── rules                   dh sequence, Release, nocheck/nodoc
│   ├── changelog               package version, the CMake version
│   ├── copyright               DEP-5, GPL-3.0-or-later
│   ├── README.Debian           build command and options for packagers
│   └── source/                 format and tar-ignore
├── packaging/
│   ├── windows/
│   │   ├── qtranslate.iss      Inno Setup installer
│   │   └── package.ps1         dist + zip + setup + SHA256SUMS
│   └── linux/
│       ├── package.sh          tar.gz, native .deb, AppImage; --target astra
│       ├── verify-deb.sh       content, Depends and install gate for a .deb
│       ├── qtranslate.desktop  freedesktop desktop entry
│       ├── trixie.Dockerfile   Debian 13 build/packaging image
│       └── trixie-packages.txt shared apt package list for the image and CI
├── doc/
│   ├── architecture.md
│   ├── handoff.md
│   ├── code-signing.md
│   ├── dictionary.md
│   ├── free-endpoints.md
│   ├── llm-actions.md
│   ├── local-translation.md
│   ├── proofreading.md
│   ├── releases/
│   │   ├── 0.9.0.md            release notes
│   │   ├── 0.9.1.md
│   │   ├── 0.10.0.md
│   │   ├── 0.11.0.md
│   │   ├── 0.12.0.md
│   │   ├── 0.13.0.md
│   │   └── 0.14.0.md
│   └── roadmap/
│       ├── README.md           map list
│       ├── debian/             native Debian packaging, closed 2026-11-14
│       └── qtranslate/
│           ├── plan.md         active roadmap
│           ├── legacy-plan.md  Russian historical archive of the old flat plan
│           ├── journal.md
│           ├── 01-documentation-migration/    ...
│           ├── 02-linux/                      ...
│           ├── 03-free-web-endpoints/         ...
│           ├── 04-local-offline-translation/  ...
│           ├── 05-proofreading/               ...
│           ├── 06-llm-actions/                ...
│           └── 07-dictionary/                 ...
├── resources/
│   ├── icons/                  app.ico, app.png
│   └── qtranslate.rc           exe icon and version
├── i18n/                       UI translations, one .ts per shipped language
│   ├── README.md
│   ├── qtranslate_ru_RU.ts
│   ├── qtranslate_es.ts
│   ├── qtranslate_de.ts
│   ├── qtranslate_fr.ts
│   ├── qtranslate_pt_BR.ts
│   ├── qtranslate_it.ts
│   ├── qtranslate_pl.ts
│   ├── qtranslate_uk.ts
│   ├── qtranslate_tr.ts
│   ├── qtranslate_zh_CN.ts
│   ├── qtranslate_ja.ts
│   ├── qtranslate_ko.ts
│   ├── qtranslate_ar.ts
│   └── qtranslate_hi.ts
├── src/
│   ├── main.cpp
│   ├── ai/
│   │   └── openaichat.h/.cpp         OpenAI-compatible Chat Completions transport
│   ├── app/
│   │   ├── appcontroller.h/.cpp
│   │   ├── commandline.h/.cpp        CLI parsing and command enum
│   │   ├── logging.h/.cpp            qtranslate.app logging category
│   │   └── singleinstance.h/.cpp
│   ├── core/                   ← static library qtranslate_core (no Widgets or WinAPI)
│   │   ├── appinfo.h/.cpp            application name and version
│   │   ├── apppaths.h                XDG config/state paths on Linux, QStandardPaths on Windows
│   │   ├── translationtypes.h        TranslationRequest/Result/Error
│   │   ├── translationservice.h/.cpp service interface + TranslationReply
│   │   ├── translationmanager.h/.cpp service registry, cache, language logic, cancellation
│   │   ├── proofreadingtypes.h       ProofreadingRequest/Issue/Result, UTF-16 offsets
│   │   ├── proofreadingservice.h/.cpp proofreading service interface + ProofreadingReply
│   │   ├── proofreadingmanager.h/.cpp proofreading registry, Window/InPlace channels
│   │   ├── proofreadingtext.h/.cpp    applying issue replacements to a text
│   │   ├── languages.h/.cpp          language table and code mapping
│   │   ├── uilanguages.h/.cpp        UI language codes, native names, resource names
│   │   ├── popupplacement.h/.cpp     popup positioning at the cursor
│   │   ├── textchunker.h/.cpp        splitting long text into chunks
│   │   ├── settings.h/.cpp           AppSettings + SettingsStore
│   │   ├── hotkeysequence.h/.cpp     parsing/serializing key combinations
│   │   └── hotkeywarnings.h/.cpp     unavailable shortcuts collected for the settings hint
│   ├── net/
│   │   └── networkmanager.h/.cpp     QNAM, proxy, timeouts, User-Agent
│   ├── services/
│   │   ├── googletranslateservice.h/.cpp
│   │   ├── googleparser.h/.cpp       pure response parsing functions
│   │   ├── deeplservice.h/.cpp
│   │   ├── deeplparser.h/.cpp
│   │   ├── deeplwebservice.h/.cpp    unofficial free web endpoint
│   │   ├── deeplwebparser.h/.cpp     pure parsing for the web endpoint
│   │   ├── mymemoryservice.h/.cpp    free MyMemory API (no key)
│   │   ├── mymemoryparser.h/.cpp     pure parsing for the MyMemory API
│   │   ├── mozhiservice.h/.cpp       free Mozhi API (no key)
│   │   ├── mozhiparser.h/.cpp        pure parsing for the Mozhi API
│   │   ├── yandexwebservice.h/.cpp   unofficial Yandex web endpoint (no key)
│   │   ├── yandexwebparser.h/.cpp    pure parsing for the Yandex web endpoint
│   │   ├── bingwebservice.h/.cpp     unofficial Bing web endpoint (no key)
│   │   ├── bingwebparser.h/.cpp      pure parsing for the Bing web endpoint
│   │   ├── reversoservice.h/.cpp     unofficial Reverso endpoint (no key)
│   │   ├── reversoparser.h/.cpp      pure parsing for the Reverso endpoint
│   │   ├── duckduckgoservice.h/.cpp  token-gated DuckDuckGo frontend (no key)
│   │   ├── duckduckgoparser.h/.cpp   pure parsing for the DuckDuckGo endpoint
│   │   ├── libretranslateservice.h/.cpp LibreTranslate HTTP client (base URL, optional key)
│   │   ├── libretranslateparser.h/.cpp  pure parsing for LibreTranslate
│   │   ├── languagetoolservice.h/.cpp LanguageTool HTTP checking (opt-in, no credentials)
│   │   ├── languagetoolparser.h/.cpp pure parsing for LanguageTool matches
│   │   ├── llmproofreadingservice.h/.cpp checking through the OpenAI-compatible provider
│   │   ├── llmproofreadingparser.h/.cpp prompt, edits, local offsets, diff fallback
│   │   ├── requestqueue.h/.cpp       serialized request queue shared by the HTTP services
│   │   ├── queuedwebservice.h/.cpp   TranslationService adapter over RequestQueue
│   │   └── openaicompatibleservice.h/.cpp  OpenAI-compatible provider
│   ├── platform/
│   │   ├── hotkeymanager.h           platform-independent interface
│   │   ├── hotkeymanager_win.cpp     RegisterHotKey
│   │   ├── hotkeymanager_linux.cpp   XGrabKey and the GlobalShortcuts portal
│   │   ├── sessiontype.h             X11 vs Wayland session detection
│   │   ├── portalshortcut.h          shared (sa{sv}) D-Bus type
│   │   ├── selectiongrabber.h
│   │   ├── selectiongrabber_win.cpp  SendInput copy shortcut
│   │   ├── selectiongrabber_linux.cpp XTest/clipboard; Wayland clipboard read
│   │   ├── autostart.h
│   │   ├── autostart_win.cpp         HKCU Run
│   │   ├── autostart_linux.cpp       XDG Desktop Entry
│   │   ├── secretprotector.h
│   │   ├── secretprotector_win.cpp   DPAPI
│   │   ├── secretprotector_linux.cpp libsecret or a 0600 fallback file
│   │   ├── windowactivation.h        right to bring a window to the foreground
│   │   ├── windowactivation_win.cpp  AllowSetForegroundWindow
│   │   ├── windowactivation_linux.cpp _NET_ACTIVE_WINDOW/XGetInputFocus
│   │   └── *_stub.cpp                stubs for platforms without a backend
│   └── ui/
│       ├── trayicon.h/.cpp
│       ├── mainwindow.h/.cpp
│       ├── popupwindow.h/.cpp
│       ├── settingsdialog.h/.cpp
│       ├── languagecombobox.h/.cpp
│       ├── translationerrortext.h/.cpp  user-facing translation error text
│       ├── proofreadingerrortext.h/.cpp user-facing checking error text
│       ├── proofreadingpanel.h/.cpp     issue list and checking-window controls
│       ├── proofreadingwindow.h/.cpp    separate checking window and its editor
│       ├── proofreadingpopupwindow.h/.cpp external-selection confirmation window
│       └── appicon.h/.cpp
└── tests/
    ├── CMakeLists.txt
    ├── fixtures/                     saved Google/DeepL/MyMemory/Mozhi/Yandex/Bing/Reverso/DuckDuckGo/LibreTranslate/LanguageTool responses (google/, deepl/, mymemory/, mozhi/, yandexweb/, bingweb/, reverso/, duckduckgo/, libretranslate/, languagetool/)
    ├── tst_appinfo.cpp
    ├── tst_autostart.cpp               Windows and Linux variants
    ├── tst_bingwebparser.cpp
    ├── tst_bingwebservice.cpp          service against a local HTTP server
    ├── tst_cli.cpp                     Linux: parser and two-process forwarding
    ├── tst_deeplparser.cpp
    ├── tst_deeplservice.cpp
    ├── tst_deeplwebparser.cpp
    ├── tst_deeplwebservice.cpp
    ├── tst_duckduckgoparser.cpp        pure DuckDuckGo response parsing
    ├── tst_duckduckgoservice.cpp       service against a local HTTP server
    ├── tst_googleparser.cpp
    ├── tst_googletranslateservice.cpp  service against a local HTTP server
    ├── tst_hotkeymanager.cpp           Windows-only
    ├── tst_hotkeymanager_x11.cpp       Linux X11 backend
    ├── tst_hotkeymanager_wayland.cpp   Linux portal backend against a mock DBus
    ├── tst_hotkey_selection_x11.cpp    Linux real manager + grabber
    ├── tst_hotkeysequence.cpp
    ├── tst_hotkeywarnings.cpp          unavailable shortcut list for the settings hint
    ├── tst_languages.cpp
    ├── tst_languagetoolparser.cpp      pure LanguageTool response parsing
    ├── tst_languagetoolservice.cpp     service against a local HTTP server
    ├── tst_llmproofreadingparser.cpp   prompt, edits, offsets, diff fallback
    ├── tst_llmproofreadingservice.cpp  service against a local HTTP server
    ├── tst_libretranslateparser.cpp    pure LibreTranslate response parsing
    ├── tst_libretranslateservice.cpp   service against a local HTTP server
    ├── tst_mainwindow.cpp              translation window: no checking UI, translate/copy paths
    ├── tst_mozhiparser.cpp
    ├── tst_mozhiwebservice.cpp         service against a local HTTP server
    ├── tst_mymemoryparser.cpp
    ├── tst_mymemoryservice.cpp
    ├── tst_networkmanager.cpp
    ├── tst_openaichat.cpp
    ├── tst_openaicompatibleservice.cpp
    ├── tst_popupplacement.cpp
    ├── tst_popupwindow.cpp
    ├── tst_proofreadingmanager.cpp    proofreading registry and channels
    ├── tst_proofreadingwindow.cpp     separate checking window and replacements
    ├── tst_proofreadingpopup.cpp      external-selection confirmation window
    ├── tst_proofreading_selection_x11.cpp Linux: real grabber + popup + paste
    ├── tst_queuedwebservice.cpp        serialized request queue with a fake service
    ├── tst_reversoparser.cpp           pure Reverso response parsing
    ├── tst_reversoservice.cpp          service against a local HTTP server
    ├── tst_secretprotector.cpp         Windows and Linux variants
    ├── tst_selectiongrabber_linux.cpp  Linux selection capture
    ├── tst_settings.cpp
    ├── tst_settingsdialog.cpp
    ├── tst_textchunker.cpp
    ├── tst_translationmanager.cpp
    ├── tst_translations.cpp            shipped .ts files: completeness and placeholders
    ├── tst_uilanguages.cpp             UI language table
    ├── tst_windowactivation_linux.cpp  Linux window helpers
    ├── tst_yandexwebparser.cpp
    └── tst_yandexwebservice.cpp        service against a local HTTP server
```

### 3.2. Mapping to the current `CMakeLists.txt`

The §3.1 tree shows the repository's current layout, and the table below maps it to the current
targets. Currently:

| Target | What is included now (0.14.0) |
|---|---|
| `qtranslate_core` | `ai/openaichat`; `core/`: `appinfo`, `apppaths`, `hotkeysequence`, `hotkeywarnings`, `languages`, `uilanguages`, `popupplacement`, `settings`, `textchunker`, `translationtypes`, `translationservice`, `translationmanager` (cache, smart language), `proofreadingtypes`, `proofreadingservice`, `proofreadingmanager`, `proofreadingtext`; `net/networkmanager`; `services/`: `bingwebparser`, `bingwebservice`, `googleparser`, `googletranslateservice`, `deeplparser`, `deeplservice`, `deeplwebparser`, `deeplwebservice`, `languagetoolparser`, `languagetoolservice`, `llmproofreadingparser`, `llmproofreadingservice`, `mozhiparser`, `mozhiservice`, `mymemoryparser`, `mymemoryservice`, `openaicompatibleservice`, `queuedwebservice`, `requestqueue`, `reversoparser`, `reversoservice`, `yandexwebparser`, `yandexwebservice` |
| `qtranslate` | `main.cpp`, `app/*` (including `commandline` and the file log), `ui/*` (`appicon`, `languagecombobox`, `mainwindow` with auto-translation, `popupwindow`, `proofreadingerrortext`, `proofreadingpanel`, `proofreadingwindow`, `proofreadingpopupwindow`, `settingsdialog`, `translationerrortext`, `trayicon`), `platform/*` (Windows and Linux backends; `Qt6::DBus` is linked on Linux), `resources/qtranslate.rc`, `resources/icons/app.ico`, `i18n/qtranslate_*.ts` |
| tests (`tests/CMakeLists.txt`) | `tst_appinfo`, `tst_autostart` (Windows/Linux), `tst_bingwebparser`, `tst_bingwebservice`, `tst_cli` (Linux), `tst_deeplparser`, `tst_deeplservice`, `tst_deeplwebparser`, `tst_deeplwebservice`, `tst_duckduckgoparser`, `tst_duckduckgoservice`, `tst_googleparser`, `tst_googletranslateservice`, `tst_hotkeymanager` (Windows), `tst_hotkeymanager_x11`/`tst_hotkeymanager_wayland` (Linux), `tst_hotkey_selection_x11` (Linux), `tst_hotkeysequence`, `tst_hotkeywarnings`, `tst_languages`, `tst_languagetoolparser`, `tst_languagetoolservice`, `tst_llmproofreadingparser`, `tst_llmproofreadingservice`, `tst_libretranslateparser`, `tst_libretranslateservice`, `tst_mozhiparser`, `tst_mozhiwebservice`, `tst_mymemoryparser`, `tst_mymemoryservice`, `tst_networkmanager`, `tst_popupplacement`, `tst_popupwindow` (offscreen), `tst_mainwindow` (offscreen), `tst_proofreadingmanager`, `tst_proofreadingwindow` (offscreen), `tst_proofreadingpopup` (offscreen), `tst_proofreading_selection_x11` (Linux), `tst_queuedwebservice`, `tst_reversoparser`, `tst_reversoservice`, `tst_secretprotector` (Windows/Linux), `tst_selectiongrabber_linux`, `tst_settings`, `tst_settingsdialog` (offscreen), `tst_textchunker`, `tst_translationmanager` (cache and smart retry), `tst_translations`, `tst_uilanguages`, `tst_windowactivation_linux`, `tst_openaichat`, `tst_openaicompatibleservice`, `tst_yandexwebparser`, `tst_yandexwebservice`; 47 tests on Windows and 53 on Linux. Each test is added by the `qtranslate_add_test(<name>)` function, links against `qtranslate_core`, and receives the `tests/fixtures` path in the `QTRANSLATE_FIXTURES_DIR` macro |

### 3.3. Build

- `qtranslate_core` — a `STATIC` library from `ai/`, `core/`, `net/`, `services/`; depends on `Qt::Core`,
  `Qt::Gui` (because of `QKeySequence` in `hotkeysequence`) and `Qt::Network`, but not on `Qt::Widgets`
  and does not use WinAPI. Both the application and the tests link against it.
- `qtranslate` — the executable (`WIN32` on Windows): `app/`, `platform/`, `ui/`, resources; links
  against `qtranslate_core` and `Qt::Widgets`, plus `user32`/`crypt32` on Windows and `Qt6::DBus` on
  Linux.
- Platform files are selected per platform: `*_win.cpp` on Windows, `*_linux.cpp` on Linux, and a
  stub only for platforms without a backend. Headers in `platform/` do not contain `<windows.h>` —
  WinAPI is visible only in `*_win.cpp`.
- UI translation: `qt_add_translations(qtranslate TS_FILES <all i18n/qtranslate_*.ts>)`, the `.qm`
  files are embedded in resources.
- `enable_testing()` + `add_subdirectory(tests)`, each test is a separate `qt_add_executable` and
  `add_test`.
- Deployment uses `qt_generate_deploy_app_script` (windeployqt) on Windows only. The distribution includes the
  `tls/qschannelbackend.dll` plugin and the MSVC CRT (`vcruntime140*.dll`, `msvcp140*.dll`,
  `concrt140.dll`): `windeployqt` does not find the runtime without `VCINSTALLDIR`, so CMake copies it
  itself. This is needed to run on Windows without the Visual C++ Redistributable installed.
  `windeployqt` itself is invoked with `NO_COMPILER_RUNTIME`,
  `--no-system-d3d-compiler`/`--no-system-dxc-compiler`, `--no-opengl-sw`, and
  `--translations ru,es,de,fr,pt_BR,it,pl,uk,tr,zh_CN,ja,ko,ar`: otherwise, with `VCINSTALLDIR` set, it
  adds `vc_redist.x64.exe` (~18 MB), the Direct3D/DXC compilers, and software OpenGL
  `opengl32sw.dll` (~20 MB), which Qt Widgets does not use. Qt translations are needed for standard
  dialogs and menus; Qt 6.12 has no file for Hindi, so those remain English. The qtranslate UI
  translation is embedded in the exe.
- On Linux the Windows deploy block is skipped with `if(WIN32)`; CMake installs `bin/qtranslate`,
  `share/applications/qtranslate.desktop`, `share/icons/hicolor/256x256/apps/qtranslate.png`, and
  `share/doc/qtranslate/LICENSE`. `packaging/linux/package.sh` owns the bundle: Qt libraries,
  plugins, Qt translations, `qt.conf`, and RPATH. The install tree keeps
  `RUNPATH $ORIGIN:$ORIGIN/../lib`.

### 3.4. Packaging, CI and release

The project version is defined once — `project(qtranslate VERSION 0.14.0)`; `AppInfo::version()`, the
`User-Agent`, the exe version resource, `debian/changelog`, and artifact names are derived from it.
The release tag is `v0.14.0`; CI compares it with `CMakeLists.txt` and fails on a mismatch.

**Portable archive.** `cmake --install <build> --prefix build/dist` creates a self-contained `bin/`,
`plugins/`, `translations/` directory with Qt, plugins, and the MSVC CRT, plus
`share/doc/qtranslate/LICENSE`. `package.ps1` checks the required files and packs the contents of
`dist` into `qtranslate-<version>-win64.zip`; the archive contains the same `bin/`, `plugins/`,
`translations/` and license, and is started via `bin\qtranslate.exe`.

**Linux packages.** The repository is a native Debian source package: `debian/` carries
`control`, `rules` (the `dh` sequence), `changelog`, `copyright` (DEP-5, GPL-3.0-or-later),
`source/format` (`3.0 (native)`) and `source/options` (default `tar-ignore` list plus `build`,
`build-*`, `out`, `.claude`). `DEB_BUILD_OPTIONS="parallel=$(nproc) nocheck nodoc"
dpkg-buildpackage -rfakeroot -us -uc` from the repository root builds
`qtranslate_<version>_amd64.deb` and writes the `.deb`, `.dsc` and `.tar.xz` to the parent directory;
`nocheck` skips the tests, `nodoc` leaves `README.Debian` out, and without `nocheck` the rules run
the 53 tests under `xvfb-run -a`. The package installs `usr/bin/qtranslate`, the desktop entry, the
256x256 icon, `copyright`, `changelog.gz` and `LICENSE.gz` (`dh_compress` gzips the 35 KB license
text under `usr/share/doc`), has no maintainer scripts, and takes `Depends` from `dh_shlibdeps`.
`packaging/linux/verify-deb.sh` is the content/`Depends`/install gate.

`packaging/linux/package.sh` builds the rest from a trixie Release tree or the `qtranslate-trixie`
image: `qtranslate-<version>-linux-x86_64.tar.gz` (bundled Qt 6.8.2, plugins, Qt translations,
`qt.conf`, `patchelf` RPATH, `share/doc/qtranslate/LICENSE`) and
`qtranslate-<version>-x86_64.AppImage` (pinned `linuxdeploy`,
`appimagetool`, and runtime), plus `SHA256SUMS-linux.txt`. The `.deb` in the same artifact set comes
from `dpkg-buildpackage` in a clean copy under the staging directory, not from a hand-staged tree;
`dbgsym`, `.changes` and `.buildinfo` stay unpublished. `--skip-appimage` is for explicit offline
runs only; CI always builds the AppImage. On Astra Linux `--target astra` produces
`qtranslate-<version>-linux-x86_64-astra.tar.gz` and `qtranslate_<version>_amd64.deb` with Astra's
Qt 6.10.2 and Astra `Depends` (same `.deb` name as trixie, so the two sets need different output
directories), plus `SHA256SUMS-linux-astra.txt`; these are local verification artifacts and are not
CI-published. Trixie artifacts require glibc 2.38+ and are never claimed to run on Astra.

**Installer.** `packaging/windows/qtranslate.iss` (Inno Setup 6.3+ / 7) installs the application
**for the current user**: `PrivilegesRequired=lowest`, the
`%LOCALAPPDATA%\Programs\qtranslate` directory, an uninstaller. UAC is not requested. Installer
languages are English and Russian. Installer tasks:

- **Start menu shortcut** — enabled by default; creates the application shortcut and the uninstaller
  shortcut.
- **Desktop shortcut** — disabled by default.
- **Autostart** — enabled by default; writes `HKCU\...\Run` with the line
  `"…\qtranslate.exe" --minimized` and synchronizes `app/autostart` in
  `%APPDATA%\qtranslate\qtranslate.ini` so the first application launch does not remove the entry.
  On update the checkbox state is taken from this setting; on uninstall the `Run` entry is removed,
  and the settings are kept.

The installer and uninstaller check `AppMutex=Local\qtranslate-app`, which the running application
(`main.cpp`) holds, so files are not replaced or deleted under a running copy.
`CloseApplications=yes` additionally lets Restart Manager close the application if the user agrees.

**Script.** `packaging/windows/package.ps1` runs `cmake --install`, checks for `qtranslate.exe`, the
Qt DLLs, `qwindows.dll`, `qschannelbackend.dll`, and the CRT, builds the zip, the installer, and
`SHA256SUMS.txt`. The `-SkipInstall` and `-SkipInstaller` parameters are for debugging packaging; CI
uses the full path. `SHA256SUMS.txt` remains a release asset but is not listed in the README and the
Downloads section.

**CI.** `.github/workflows/build.yml` has two build jobs:
1. Windows (`windows-latest`): `install-qt-action` installs Qt 6.8.3 LTS MSVC 2022 x64 (aqtinstall
   does not yet support the Qt 6.12 repository layout; local development uses 6.12, the project
   requires 6.5+); `ilammy/msvc-dev-cmd` sets up MSVC; CMake (Ninja) builds Release; `ctest` runs
   with `QT_QPA_PLATFORM=offscreen`; Chocolatey installs Ninja and Inno Setup; `package.ps1` builds
   the artifacts; `upload-artifact` stores `build/artifacts/*` as `qtranslate-windows-x64`.
2. Linux (`Linux x64 (trixie)` on `ubuntu-latest`, `container: debian:trixie`): `git` and
   `ca-certificates` are installed before checkout, then the shared list from
   `packaging/linux/trixie-packages.txt` (it includes `debhelper`, `fakeroot` and `pkg-config`);
   CMake Release with `-DCMAKE_PREFIX_PATH=/usr`; build;
   `timeout 300 xvfb-run -a ctest --test-dir build/ci --output-on-failure`; `package.sh` without
   `--skip-appimage`, which builds the native `.deb` through `dpkg-buildpackage`;
   `packaging/linux/verify-deb.sh` on the resulting `.deb`; `upload-artifact` stores
   `build/artifacts-linux/*` as `qtranslate-linux-x64` with hidden files excluded, so the staging
   directory and `dbgsym` are not published.

The workflow runs on push to `main`, on pull requests, and manually. On a `v*` tag the release job
with `contents: write` needs both build jobs, downloads both artifact sets into `artifacts`, and
creates/updates the GitHub Release with the installer, the zip, `SHA256SUMS.txt`, the Linux tar.gz,
the `.deb`, the AppImage, and `SHA256SUMS-linux.txt`; the notes come from `doc/releases/<version>.md`.
The checksum files remain assets but are not advertised in the README/Downloads. A repeated run
overwrites the release files (`gh release upload --clobber`). The real GitHub run and a tag
publication require the user's explicit approval and are not part of local verification.

**Signing.** There is no code signing yet: the project has no certificate, and SmartScreen may show a
warning. Adding signing does not change the artifact format or the CI steps (it needs a secret with
the certificate and a `signtool` invocation).

---

## 4. Modules

### 4.1. `main.cpp` and `SingleInstance`

`main()`:

1. Creates `QApplication`, sets `applicationName`/`applicationVersion`,
   `setQuitOnLastWindowClosed(false)` — otherwise hiding the last window would end the process.
   `organizationName` is deliberately not set so that data lives in `%APPDATA%\qtranslate`
   (see §4.11). On Windows a named mutex `Local\qtranslate-app` is additionally created; the installer
   and uninstaller check it (`AppMutex`, §3.4).
2. Parses the arguments (`QCommandLineParser`): `--minimized` (passed from autostart) and
   `--verbose` (verbose log).
3. `SingleInstance` (key `qtranslate-<user name>`):
   - The primary instance is elected by taking the lock file `%TEMP%\qtranslate-<user>.lock`
     (`QLockFile`). This is atomic, and the lock of a crashed process is detected by PID and taken
     over. A `QLocalServer` alone is not enough: there is a race window between a failed connect
     attempt and `listen()` if two instances start at the same time.
   - Failed to take the file — the program is already running: connect to its `QLocalServer`
     (retrying for up to 1 s if the server is not up yet), send `activate` (or `noop` with
     `--minimized`), and exit with code 0. Before `activate`, `AllowSetForegroundWindow(ASFW_ANY)` is
     called so the primary instance can bring the window to the foreground.
   - Taken — start the `QLocalServer` and show the main window on the `activate` command.
4. Loads settings and installs a `QTranslator` for the UI language.
5. Creates `AppController` and starts the event loop.

Without second-instance protection, starting again from the shortcut (or autostart plus a manual
start) would produce two processes that would not share the hotkeys.

### 4.2. `AppController`

The only class that knows about all modules. It owns them (through a `QObject` tree or
`std::unique_ptr`) and implements the scenarios from §5.

Responsibilities:

- creating the modules in the right order (§5.1);
- handling `HotkeyManager::activated(action)` → selection capture → translation → showing the result;
- applying changed settings (`SettingsStore::changed`): re-registering hotkeys, changing the proxy,
  syncing autostart, switching the service;
- showing tray notifications (autostart error, network error when the window is hidden) and collecting
  unavailable global shortcuts for the hint in the settings dialog;
- clean shutdown: unregistering hotkeys, saving window geometry.

`AppController` contains no translation business logic (that is in `TranslationManager`) and does not
draw UI.

### 4.3. Hotkeys — `HotkeyManager`

```cpp
enum class HotkeyAction { TranslateToPopup, TranslateAndReplace, TranslateToMainWindow,
                           ShowMainWindow, ProofreadSelection };

class HotkeyManager : public QObject {
    Q_OBJECT
public:
    // false — the combination is taken by another program or is not supported
    bool registerHotkey(HotkeyAction action, const QKeySequence &seq);
    void unregisterHotkey(HotkeyAction action);
    void unregisterAll();
    // Temporarily disable everything: entering a new combination, a manual pause, or
    // a fullscreen application in the foreground.
    void setSuspended(bool suspended);
    bool isSuspended() const;
    QKeySequence hotkey(HotkeyAction action) const;
signals:
    void activated(HotkeyAction action);
    // The reason is the WinAPI text (for example, "Hot key is already registered")
    void registrationFailed(HotkeyAction action, const QKeySequence &seq,
                            const QString &reason);
};
```

Windows implementation (`hotkeymanager_win.cpp`):

- `RegisterHotKey(nullptr, id, modifiers | MOD_NOREPEAT, vk)`. With `hWnd = nullptr` the `WM_HOTKEY`
  message arrives in the thread queue; `QAbstractNativeEventFilter` installed via
  `QCoreApplication::installNativeEventFilter` catches it (event type `"windows_generic_MSG"`).
- `MOD_NOREPEAT` excludes auto-repeat when the key is held down.
- The `QKeySequence` → `(MOD_*, VK_*)` translation is in `core/hotkeysequence` (a pure function covered
  by tests): letters and digits match ASCII, `F1–F24`, `Insert`, `Pause`, etc. — by table.
- If `RegisterHotKey` returns an error (`ERROR_HOTKEY_ALREADY_REGISTERED`), the method returns `false`,
  emits `registrationFailed` with the error text; `AppController` logs it and lists the combination in
  the settings dialog. No tray balloon is used, because it would hide the tray icon while it lives (see
  the tray notes above); Linux backends go through the same path.
- The registration id is `1 + int(action)` (`RegisterHotKey` range 0x0001–0xBFFF). `setSuspended(true)`
  unregisters the hotkeys but remembers the combinations; `setSuspended(false)` registers them again
  and reports errors through the same signal.
- At startup three default combinations are registered: Ctrl+Q (`TranslateToPopup`), Ctrl+Shift+Q
  (`TranslateAndReplace`), and Ctrl+W (`TranslateToMainWindow`). `ShowMainWindow`,
  `ProofreadSelection` and `ProofreadAndReplace` are not assigned yet; the last two are the external
  text-checking actions, and empty `proofreading/hotkey`/`proofreading/replaceHotkey` register
  nothing.
- `AppController` checks `Platform::isFullscreenForegroundWindow()` every 500 ms: if another
  application owns a fullscreen window (a game, fullscreen video), all global combinations are
  unregistered via `setSuspended(true)`. When the fullscreen window loses focus, they are registered
  again. This way a game gets Ctrl+Q/Ctrl+W instead of QTranslate. The check excludes QTranslate's own
  windows and maximized windows with a normal frame.
- The tray menu has a manual **Pause hotkeys** checkbox — it unregisters all combinations until it is
  enabled again (for example, if a game is not detected as fullscreen). The pause is not persisted
  between launches. Entering a new combination in settings also suspends registration; after the
  dialog closes, the state is recalculated taking the manual pause and fullscreen mode into account.
- The auto-pause is controlled by the `hotkeys/pauseInFullscreen` setting (default `true`, the
  **Hotkeys** tab). If it is disabled, the timer keeps running, but a fullscreen application no longer
  unregisters the combinations; the manual pause in the tray remains available.

Default settings:

| Action | Default |
|---|---|
| `TranslateToPopup` | `Ctrl+Q` |
| `TranslateAndReplace` | `Ctrl+Shift+Q` |
| `TranslateToMainWindow` | `Ctrl+W` |
| `ShowMainWindow` | not assigned |
| `ProofreadSelection` | not assigned |

> **Decision.** Global registration takes the combination from **all** programs: Ctrl+W will no
> longer close tabs in browsers and editors, Ctrl+Q will no longer close programs. The project owner
> does not use these combinations for closing, so Ctrl+Q / Ctrl+Shift+Q / Ctrl+W remain the defaults,
> without warnings or a first-run wizard. They can be changed in settings. In fullscreen applications
> the combinations are unregistered automatically, and for other cases there is a manual pause in the
> tray. Triggering "only when there is a selection" is impossible: at the moment of pressing it is
> unknown whether there is a selection.

### 4.4. Selected text capture — `SelectionGrabber`

Windows selection capture sends a copy shortcut to the foreground window and reads the clipboard.

```cpp
class SelectionGrabber : public QObject {
    Q_OBJECT
public:
    using Callback = std::function<void(const QString &text)>; // empty string — nothing selected
    void grab(Callback cb);       // asynchronous; a repeated call while grabbing is ignored
    bool isBusy() const;
    void cancel();                // stop grabbing and restore the clipboard
    void setMaxLength(int length);
    void setRestoreClipboard(bool restore);
};
```

Algorithm (a state machine on `QTimer`, no blocking):

1. **Waiting for key release.** The user is still holding Ctrl and W. Poll `GetAsyncKeyState` every
   10 ms until the modifiers are released, but no longer than 300 ms. If Alt/Shift/Win are still
   pressed, send a synthetic release for them; otherwise the application would get Ctrl+Alt+C and the
   like.
2. **Clipboard snapshot.** Copy all formats of the current `QMimeData` (only if "restore clipboard
   after copying the selection" is enabled, enabled by default). Remember
   `GetClipboardSequenceNumber()`.
3. **Copy.** Look up the executable image of the foreground window's owning process. When
   `app/herdrCopyWithShift` is enabled and the image basename matches `herdr-app.exe` case
   insensitively, send Ctrl↓ Shift↓ C↓ C↑ Shift↑ Ctrl↑ in a single `SendInput` call. The default
   chord for other windows or an unresolved process image is Ctrl↓ C↓ C↑ Ctrl↑. If the foreground
   window disappears or changes during lookup, cancel the copy.
   Herdr's selection is a terminal highlight that the program behind it cannot see, and Herdr
   clears it after copying. A paste would land at the program's cursor next to the original, so
   translate-and-replace and both proofreading replace actions do not paste into a Herdr window
   (`Platform::isHerdrWindow()`): the result goes to the clipboard with a message instead.
4. **Waiting for a change.** Every 10 ms compare `GetClipboardSequenceNumber()` with the remembered
   one, at most 400 ms. If it did not change, there is no selection, `cb("")`.
5. **Reading.** `CF_UNICODETEXT` is read directly through WinAPI, not through `QClipboard`: after the
   sequence number changes, Qt's cache may still hold the old data. The text is trimmed at the edges
   and limited in length (`translation/maxLength`, 20,000 characters by default; the cut does not
   split a surrogate pair).
6. **Restore.** Put the saved snapshot back. `ExcludeClipboardContentFromMonitorProcessing` and
   `CanIncludeInClipboardHistory = 0` formats are added to the restored data so the restore does not
   clutter the clipboard history (Win+V) and clipboard managers.
7. `cb(text)` exactly once.

Limitations (to be described in the help):

- **UIPI.** A normal process cannot send input to the window of a process running as administrator.
  Selection in such windows is not captured; `SendInput` silently does nothing.
- Programs where Ctrl+C means something else (terminals — interrupt), or where copying is disabled.
- The copy is performed by the source program itself, without exclusion formats, so an
  entry may appear in the Win+V history. The formats in step 6 protect only the clipboard restore. The
  UI Automation strategy (§9.2) fully avoids this; until then the limitation is considered accepted.

Possible evolution: a strategy through **UI Automation** (UIA) that does not touch the clipboard.
Instead of `SendInput` Ctrl+C, the application gets the active element through `IUIAutomation`, finds
`TextPattern`, and reads the selection through `GetSelection()`/`GetText()`. The clipboard, Win+V
history, and the synthetic keypress are then not used.

UIA works only where the application implements TextPattern: modern browsers, Notepad, Office, many
WPF/UWP applications. Games, custom controls, some Java/Qt programs, and terminals do not expose text
this way, so the `grab()` interface does not change: internally a strategy chain "UIA → clipboard"
with the same fallback will appear.

UIPI remains a limitation for UIA too: a normal process cannot read the windows of a process running
as administrator. Bypassing it requires the `uiAccess` flag in the manifest, and that needs
application signing and installation into a protected directory such as `Program Files`; a per-user
installation in `%LOCALAPPDATA%\Programs` does not satisfy this. Therefore capture in elevated windows
is considered a separate limitation, not part of the basic UIA implementation.

### 4.5. Translation: types and service interface

`core/translationtypes.h`:

```cpp
struct TranslationRequest {
    QString text;
    QString sourceLang;   // internal code or "auto"
    QString targetLang;   // internal code
};

enum class TranslationError {
    None,
    Network,        // no connection, proxy, DNS, or TLS error
    Timeout,
    Auth,           // invalid/missing API key (HTTP 401/403)
    QuotaExceeded,  // DeepL 456, Google Cloud quota
    RateLimited,    // HTTP 429
    ServiceUnavailable, // blocked or temporarily unavailable web endpoint (HTML/403);
                        // not used by official APIs
    TooLong,        // request size limit exceeded
    UnsupportedLanguage,
    BadResponse,    // the response could not be parsed
    Cancelled,
    EmptyText,      // nothing to translate; determined before the request
};

struct TranslationResult {
    QString translatedText;
    QString detectedSourceLang;   // internal code if the service returned it
    QString serviceId;
    TranslationError error = TranslationError::None;
    QString errorMessage;         // technical details for the user/log, without the text itself
    bool ok() const;
};
```

The user-facing error text is assembled by the UI (`ui/translationerrortext`): a title by error kind
(translatable) and `errorMessage` in parentheses, for example "Network error (Host … not found)".

`core/translationservice.h`:

```cpp
class TranslationReply : public QObject {
    Q_OBJECT
public:
    // A ready reply for errors before the network: finished() will arrive through the event loop
    static TranslationReply *createFinished(const TranslationResult &r, QObject *parent = nullptr);
    const TranslationResult &result() const;
    bool isFinished() const;
    void abort();                 // → error = Cancelled, finished() is emitted once
signals:
    void finished();              // exactly once and never from inside translate()
protected:
    void finish(const TranslationResult &r);   // for implementations; repeated calls are ignored
    virtual void abortImpl();                  // stop network work
};

class TranslationService : public QObject {
    Q_OBJECT
public:
    virtual QString id() const = 0;            // "google", "deepl", "llm", "mymemory", "mozhi", "yandex-web", "bing-web", "reverso"
    virtual QString displayName() const = 0;
    virtual bool isConfigured() const = 0;     // DeepL without a key — false
    virtual QString configurationError() const { return {}; } // hint if not configured
    virtual QStringList sourceLanguages() const = 0;  // internal codes, without "auto"
    virtual QStringList targetLanguages() const = 0;
    virtual void applySettings(const AppSettings &s) = 0;   // keys, mode, variant
    // Returns the reply object; the caller owns it (deleteLater after finished)
    virtual TranslationReply *translate(const TranslationRequest &req) = 0;
};
```

- `abort()` first finishes the reply with `Cancelled` and then calls `abortImpl()`. Therefore an error
  reported by the aborted network request no longer changes anything.
- `finished()` is not emitted inside `translate()`, even if the reply is known immediately (unsupported
  language, empty text): the caller must have time to connect. `createFinished()` exists for this.
- The caller may delete the reply before `finished()` — this cancels the request without a signal.
- `applySettings()` applies keys, the Google mode, the DeepL English variant, and OpenAI-compatible
  provider settings without recreating the services.
- `configurationError()` returns a specific hint when `isConfigured() == false` (for example, "The
  provider needs a model."); `TranslationManager` shows it instead of the generic API key message.

All translation services are equal providers. `TranslationService` has no opt-in capability: a
no-key web service is registered, listed in the pickers and used exactly like Google or DeepL, and
`TranslationManager` makes no permission check before a request. The unofficial nature of an
endpoint is a warning in its settings hint, not a gate. `ServiceUnavailable` remains the error kind
for a blocked or HTML response from a free web endpoint; the official API paths do not use it.

The shared request queue. `QueuedWebService` (in `qtranslate_core`) serializes the replies of a
service that talks to one host: one instance per host, at most one active reply, and the next reply
starts no sooner than `rateLimitMs()` after the last network request. A reply reports every request
with `noteRequestSent()` right before handing it to `QNetworkAccessManager`, so the pause covers the
initial request, retries, and later chunks alike. A reply keeps its queue slot until it finishes; a
multi-chunk protocol therefore sends its chunks sequentially inside one slot and paces them with
`rateLimitMs()` instead of enqueuing every chunk as a separate reply. A reply that is finished while
queued is skipped, and a reply deleted while active is dropped through `QPointer`/`destroyed`. The
default pause is 2000 ms (the moved DeepL value); a service overrides it in its constructor, and
`setRateLimitMs(0)` disables the pause for tests only. The base knows no endpoints, service
settings or UI; `DeepLWebService`, `MyMemoryService`, `MozhiService`,
`YandexWebService`, `BingWebService`, `ReversoService`, `DuckDuckGoService` and
`LibreTranslateService` use it; MyMemory sets 350 ms, Mozhi 500 ms, Yandex web 750 ms, Bing web
1000 ms, Reverso 600 ms, DuckDuckGo 1000 ms and LibreTranslate 500 ms.

Each service receives a `NetworkManager` pointer (the shared `QNetworkAccessManager` and
`makeRequest()` with a timeout and `User-Agent`) and does not create its own manager — this way the
proxy is configured in one place.

Response parsing is moved to pure functions (`googleparser`, `deeplparser`):
`QByteArray → TranslationResult`. This makes it possible to test them on saved responses without the
network.

### 4.6. `GoogleTranslateService`

Two modes, selected in settings:

**1. Free (no key, default).** The unofficial endpoint used by browser extensions:

```
POST https://translate.googleapis.com/translate_a/single?client=gtx&sl=<src|auto>&tl=<dst>&dt=t
Content-Type: application/x-www-form-urlencoded

q=<text>
```

POST instead of GET — to avoid hitting the URL length limit. The response is nested JSON arrays:
`data[0]` — a list of sentences `[translation, original, …]` (translations are concatenated),
`data[2]` — the detected source language code.

Risks: the endpoint is undocumented, may change, or return HTTP 429 on frequent requests. The parser
must be tolerant of extra/missing fields and return `BadResponse` on an unexpected format instead of
crashing.

What is known about the endpoint responses (old plan stage 2) and how
`GoogleParser::parseFreeResponse` accounts for it:

- rows in `data[0]` where the first element is not a string (transliteration `[null, null, "…"]` with
  `dt=rm`) are skipped;
- the language is taken from `data[2]`, or from `data[8][0][0]` if it is absent; the code is
  translated to the internal one taking synonyms into account: Hebrew arrives as `iw`, Chinese as
  `zh-CN` (§4.8). An unknown code — an empty `detectedSourceLang`, not an error;
- older versions returned "sparse" arrays (`[,,"en"]`, which is not JSON) — before re-parsing, `null`
  is inserted into the gaps;
- an unknown target language code does not produce an error: HTTP 200 with untranslated text arrives.
  Therefore codes are checked before the request: a language not in the table → `UnsupportedLanguage`
  immediately.

Free mode errors (`GoogleParser::errorForFreeHttpStatus` and the network layer):

| Situation | `TranslationError` |
|---|---|
| HTTP 429, 403 (the endpoint blocks frequent requests this way) | `RateLimited` |
| HTTP 413, 414 | `TooLong` |
| HTTP 5xx | `Network` (`errorMessage` = "HTTP 503") |
| other non-2xx | `BadResponse` |
| transfer timeout (`TimeoutError`/`OperationCanceledError` without our `abort()`) | `Timeout` |
| other `QNetworkReply` errors | `Network`, `errorMessage` = Qt error text |

The Qt error text contains the request URL. In free mode the URL contains neither text nor secrets; in
Cloud API mode (the key in `?key=`) this text must not be shown or written to the log as is — take
this into account in old plan stage 6.

For tests the endpoint address is replaced (`setEndpoint()`): `tst_googletranslateservice` starts a
local HTTP server.

**2. Google Cloud Translation API v2 (with a key).**

```
POST https://translation.googleapis.com/language/translate/v2?key=<KEY>
Content-Type: application/json

{"q": "…", "target": "ru", "source": "en", "format": "text"}
```

Response: `data.translations[].translatedText` and `detectedSourceLanguage`. `source` is not sent if
"auto" is selected.

Long text is split by `TextChunker` into chunks of up to 5000 characters (UTF-16) at
paragraph/sentence boundaries. A test POST of ~6900 characters to gtx passes, but the limit is
undocumented, so splitting is always done. The chunks are sent sequentially, and the result is
concatenated; on an error in any chunk the request finishes with that error. Spaces and newlines at
the edges of each chunk do not go into the request and are put back when concatenating — the service
may not preserve them, and at chunk boundaries this would break formatting. The detected language is
taken from the first chunk that has it.

Cloud API errors: 401/403 → `Auth`, 429 → `RateLimited`, 413 → `TooLong`, 5xx → `Network`, otherwise →
`BadResponse`. Google responds to an invalid key with code 400 and the text "API key not valid", so
`errorForCloudResponse(status, body)` checks the body and classifies such a 400 as `Auth`;
`quotaExceeded` and `rateLimitExceeded` in the body of a 400/403 produce the corresponding errors.
`errorMessage` contains only `HTTP <code>`, without the URL or key. For tests the address is replaced
by `setCloudEndpoint()`.

### 4.7. `DeepLService`

One `deepl` service with a mode in settings, like Google: `deepl.mode = api | free-web`.

- **API** — official DeepL, requires an API key. DeepL API Developer (formerly Free) has 1,000,000
  characters **in total**, with no monthly reset; after the limit, Growth/Pro is required. Without a
  key `isConfigured() == false`: an attempt to translate returns an `Auth` error with a hint to open
  settings.
- **Free web** — the unofficial web endpoint without a key, details in §4.7.1. It is switched in the
  same "DeepL" block; there is no separate service in the list. Old settings
  `translation/service=deepl-web` migrate to `service=deepl` + `deepl.mode=free-web`.

```
POST https://api-free.deepl.com/v2/translate     ← the key ends with ":fx"
POST https://api.deepl.com/v2/translate          ← otherwise
Authorization: DeepL-Auth-Key <KEY>
Content-Type: application/json

{"text": ["…"], "target_lang": "RU", "source_lang": "EN"}
```

- The host is chosen automatically by the `:fx` key suffix.
- Authorization by header only; passing the key in the body/URL is deprecated at DeepL.
- `source_lang` is not sent with "auto"; the target `en` is replaced by the variant from settings
  (`EN-US`/`EN-GB`).
- Response: `translations[].text`, `translations[].detected_source_language`.
- Error codes: 403 → `Auth`, 456 → `QuotaExceeded`, 429 → `RateLimited`, 413 → `TooLong`, 5xx →
  `Network`; `errorMessage` contains only `HTTP <code>`.
- The request body limit is 128 KiB; long text is split by `TextChunker` and sent in **one** request
  as a `text` array. Spaces at the edges of chunks are not sent and are restored when concatenating
  the response in order.
- In settings the **Check key** button calls `GET /v2/usage` with the key from the input field and
  shows `character_count`/`character_limit` or a clear error. Check errors do not contain the key.

### 4.7.1. The `free-web` mode — the free DeepL web endpoint

The internal `DeepLWebService` (with service id `deepl`) is used by the `DeepLService` facade when the
`free-web` mode is selected. No key is needed; settings show a warning that the endpoint is
unofficial. The service list keeps a single "DeepL" item.

```
POST https://oneshot-free.www.deepl.com/v1/translate
Authorization: None
Accept: application/json
Content-Type: application/json

{"text": ["…"], "source_lang": "de", "target_lang": "pt-BR"}
```

- `source_lang` is not sent with "auto".
- DeepL codes are converted to the web endpoint form: base languages in lowercase (`DE` → `de`),
  regional ones — `pt-BR`, `en-US`, `zh-Hans`. The endpoint treats an uppercase base code (`DE`) as
  unknown and silently returns the source text, so the conversion is mandatory.
- Response: `translations[].text`, `translations[].detected_source_language`; the format matches the
  official API, and parsing reuses `DeepLParser`.
- The chunk limit is 5000 characters. Chunks go in one request as a `text` array; edge spaces are not
  sent and are restored when concatenating.
- Requests to the host are serialized by the shared `QueuedWebService` queue with the unchanged 2 s
  pause, so they go no more often than once every 2 s, including requests from the main window, the
  popup, and selection replacement. On `429` — a 3 s pause and one retry; the retry reports its
  request to the queue as well. `403` is treated as a block/limit (`RateLimited`), `413` → `TooLong`,
  `5xx` → `Network`.
- `isConfigured() == true`; no key or cookies are used. The text and response body are not written to
  the log.
- Tests — `tst_deeplwebparser`, `tst_deeplwebservice`, `tst_queuedwebservice` (the shared queue with
  a fake service), and the `free-web` mode in `tst_deeplservice`;
  live requests are only run as a manual smoke because the endpoint is unstable and rate-limited.
  Switching the mode in the UI: `deeplMode` in `SettingsDialog`, the API key field is disabled in
  `free-web`.

### 4.7.2. `OpenAiCompatibleService` — translation via an OpenAI-compatible API

The `llm` service with a configurable name: for `openrouter.ai` it shows **OpenRouter**, for
`api.openai.com` — **OpenAI**, for a local address — **Local LLM**, for other hosts — the host itself.
This is one adapter, not a separate class per provider: OpenRouter, OpenAI, TeamRouter, Ollama,
LM Studio, llama.cpp, and other `POST /chat/completions` implementations use one protocol.

```
POST <baseUrl>/chat/completions
Authorization: Bearer <KEY>          ← not sent for a local address without a key
Content-Type: application/json
HTTP-Referer: https://github.com/youkaicat/QTranslate
X-Title: qtranslate
```

- `baseUrl` defaults to `https://openrouter.ai/api/v1`. `OpenAiChat::chatCompletionsUrl()` accepts both
  the full `.../v1/chat/completions` and a base without `/v1` (for Ollama/llama.cpp). OpenRouter offers
  free models (`openrouter/free`), but limits and quality depend on the model.
- The model is set as a string; for OpenRouter the default is `openrouter/free`, the **Load models**
  button checks the key via `GET /key` (OpenRouter only) and fills the list from `GET /models`. For a
  local server the key is optional, and `/key` is not requested.
- Request: `messages` from a system and a user message, `temperature=0.2`, `stream=false`; the user
  text is passed as data, not as instructions.
- With `auto` the model is asked to return JSON `{"detected_language":"en","translation":"..."}`; with
  an explicit source language detected is taken from the request. Markdown wrappers and plain text are
  supported as a fallback, so weak models do not break translation.
- Spaces at the edges of the source text are preserved; the text itself and the response are not
  written to the log.
- Errors: 401/403 → `Auth`, 402 → `QuotaExceeded`, 429 → `RateLimited`, 413 → `TooLong`, 5xx →
  `Network`, 4xx → `BadResponse`; `finish_reason=length` → `TooLong`.
- In `AppSettings` the `[llm]` group: `baseUrl`, `apiKey` (DPAPI), `model`. When the base URL or model
  changes, the `TranslationManager` cache is cleared.
- Requests go through the shared `NetworkManager`, so the system/manual HTTP/SOCKS5 proxy and timeout
  apply as for the other services. The **Load models** button uses a temporary manager with the
  proxy/timeout from the dialog fields that have not been saved yet.
- The `src/ai/openaichat.*` transport does not depend on `TranslationService`: future AI actions and
  the dictionary will use it too.

### 4.7.3. `MyMemoryService` — free no-key API

The `mymemory` service uses the public MyMemory API (see [`free-endpoints.md`](free-endpoints.md),
§6). It needs no key and works out of the box (`isConfigured() == true`); it is an ordinary
registered provider, available in the pickers like the other services. There is no `[mymemory]`
settings group and no key, URL or email setting.

```
GET https://api.mymemory.translated.net/get?q=<text>&langpair=<src>|<dst>&mt=1
Accept: application/json
```

- The source language is explicit only: with `auto` the reply finishes with `UnsupportedLanguage`
  before any request; the same happens for a language the catalogue does not support. Once the
  source is explicit, empty text returns `EmptyText` before the request.
- The request is a `GET` with the text in the query. The chunk limit is 500 UTF-8 bytes:
  `TextChunker::splitUtf8` cuts the text so that no chunk exceeds the limit and no multi-byte
  sequence is split. Edge whitespace is not sent and is restored when the parts are joined; a part
  that is only whitespace is not sent at all.
- Every chunk is a separate request, but all chunks of one reply stay inside one queue slot of
  `QueuedWebService` (§4.5) and are paced sequentially by the service's 350 ms. The pause applies
  between chunks and between replies from all channels; requests to the host never overlap.
- Response fields: `responseData.translatedText` (required), `responseStatus` (a number or a numeric
  string; missing means 200), `responseDetails`, `quotaFinished` (a bool or a `"true"`/`"false"`
  string) and the optional `responseData.detectedLanguage`. The parser fills `detectedSourceLang`
  from `detectedLanguage` when present; MyMemory normally reports none because the source is
  explicit, and the service keeps the first non-empty value across chunks.
- Errors:

  | Condition | `TranslationError` |
  |---|---|
  | HTTP 403 or 429 | `RateLimited` |
  | `quotaFinished` true, or a quota/daily-limit text in `responseDetails` | `QuotaExceeded` |
  | HTTP 413 or 414, or a query-length text in `responseDetails` | `TooLong` |
  | HTTP 5xx | `Network` |
  | an HTML body | `ServiceUnavailable` |
  | an invalid-language text in `responseDetails` | `UnsupportedLanguage` |
  | malformed JSON, no translated text, an unknown `responseStatus`, other 4xx | `BadResponse` |
  | transfer timeout | `Timeout` |

  The error messages are fixed literals: the URL contains the text and `responseDetails` can repeat
  it, so neither the details, the body nor the URL is echoed to the user or the log. HTTP statuses
  are classified by `MyMemoryParser::errorForHttpStatus()`, body statuses by `parseResponse()`.
- A failed chunk fails the whole reply and stops the remaining chunks. Cancellation aborts the
  active request and drops the reply from the queue.
- No `de` email parameter: the anonymous quota is enough for a fallback, and a flow that sends a
  personal email address to a third party needs a separate user decision. For the same reason the
  service has no key, URL or email setting.
- Tests: `tst_mymemoryparser` (saved fixtures) and `tst_mymemoryservice` (a local `QTcpServer`),
  plus the `mymemory` branch in `tst_languages` and `splitUtf8` in `tst_textchunker`. No test
  contacts the real endpoint; a live smoke is manual only.

### 4.7.4. `MozhiService` — free multi-engine proxy

The `mozhi` service talks to a Mozhi instance (see [`free-endpoints.md`](free-endpoints.md), §5):
one integration gives access to several public translation engines through a public or a
self-hosted instance. It needs no key (`isConfigured() == true`) and is an ordinary registered
provider like MyMemory (§4.7.3).

The service is configured in `[mozhi]`:

- `instance` — the base URL of the instance, default `https://mozhi.adminforge.de`. The user can
  replace it with a public or self-hosted instance; credentials, a query and a fragment are
  rejected by the settings normalization, and trailing slashes are removed.
- `engine` — the translation engine on that instance, default `google`. The documented ids are
  `google`, `deepl`, `duckduckgo`, `libretranslate`, `mymemory`, `reverso` and `yandex`.

There is no hidden instance rotation and no key field, so the text goes only to the instance the
user configured.

```
GET <instance>/api/translate?engine=<engine>&from=<src>&to=<dst>&text=<text>
Accept: application/json
```

The instance is a base URL, and a path prefix is kept: `https://host/mozhi` becomes
`https://host/mozhi/api/translate`, while a bare origin becomes `https://host/api/translate`.

- Languages reuse the Google column (§4.8): `zh-Hans` → `zh-CN`, `zh-Hant` → `zh-TW`,
  `he` → `iw`, `jv` → `jw`, `nb` → `no`, `fil` → `tl`, `pt-BR` → `pt`; `mozhiCodeOf()` is the
  single fix point in `languages.cpp`. `auto` is sent as `auto` because the default `google`
  engine accepts it; a pair the instance rejects becomes `UnsupportedLanguage`, never a guessed
  language. An engine can pass an upstream error through `translated-text` with HTTP 200
  (observed with `engine=mymemory` and `auto`), so `auto` depends on the engine and the default
  `google` is the supported choice.
- Chunking: at most 5000 UTF-16 code units per request via `TextChunker::split`. A reply sends
  its chunks sequentially inside one `QueuedWebService` slot and pauses 500 ms between requests;
  edge whitespace is restored at the joints, and a whitespace-only part is not sent. A failed
  chunk fails the whole reply, so there is no partial result. Both 5000 units and 500 ms are
  conservative assumptions, not measured limits; HTTP 413/414 (`TooLong`) is the signal that the
  percent-encoded URL got too long.
- Every request uses `SameOriginRedirectPolicy`: a cross-origin redirect is refused, so the text
  cannot silently move to another host.
- Response fields: `translated-text` (required), `detected`, `source_language` and
  `target_transliteration`. `detected` fills `detectedSourceLang` through
  `Languages::fromServiceCode()`; when it is missing or unknown, a non-`auto` `source_language`
  is used instead.
- Errors:

  | Condition | `TranslationError` |
  |---|---|
  | HTTP 403/429, a rate-limit body, or `status code: 403`/`429` | `RateLimited` |
  | HTTP 413/414 | `TooLong` |
  | HTTP 5xx without a recognised body | `Network` |
  | an HTML page, a disabled engine, or a JSON `error` | `ServiceUnavailable` |
  | an invalid-language body | `UnsupportedLanguage` |
  | malformed JSON, a missing/empty `translated-text`, an unknown non-2xx status | `BadResponse` |
  | timeout / `abort()` | `Timeout` / `Cancelled` |

  The body is classified before the HTTP status, because Mozhi reports rate limits and disabled
  engines as plain text even with HTTP 200 or 500. Messages are fixed literals and never contain
  the text, the body or the full URL; network errors use
  `NetworkManager::describeNetworkError(request, false)`, never `QNetworkReply::errorString()`.
- `applySettings()` reads the normalized `[mozhi]` values. `AppController` clears the translation
  cache when the effective instance or engine changes and does not abort an in-flight reply.
- Tests: `tst_mozhiparser` (saved fixtures) and `tst_mozhiwebservice` (a local `QTcpServer`), the
  `mozhi` branch in `tst_languages`, and the settings/UI cases in `tst_settings` and
  `tst_settingsdialog`. CTest never contacts a real instance; a live smoke is manual only.

### 4.7.5. `YandexWebService` — unofficial Yandex web endpoint

`YandexWebService` implements the unofficial `api.browser.yandex.com` endpoint. Its id is
`yandex-web`, its display name is `Yandex`, and it needs no key (`isConfigured() == true`); it is an
ordinary registered provider like MyMemory (§4.7.3) and Mozhi (§4.7.4). There is no key or URL
field and no `[yandex]` settings group; `applySettings()` is a no-op and no `AppSettings`/INI key or
cache reset is added. `AppController` registers it second, after Google.

Request:

```
POST https://api.browser.yandex.com/instaserp/translate
Content-Type: application/x-www-form-urlencoded
Accept: application/json

text=<text>&brandID=int&statLang=<target>&targetLang=auto&locale=<target>&clid=2270494&disable=serp&use_llm_srv=0
```

Both names and values are percent-encoded as UTF-8 (`QUrl::toPercentEncoding`), so a space, `&`, `=`,
`+` or `%` in the text cannot break the body. The endpoint is fixed (`defaultEndpoint()`);
`setEndpoint()` is only the test seam for a local `QTcpServer`.

- Browser User-Agent: `browserUserAgent()` returns a fixed desktop Chrome/YaBrowser string and is set
  on this request only, after `NetworkManager::makeRequest()`. The shared `makeRequest()`,
  `AppInfo::userAgent()` and every other service keep the application User-Agent. This is protocol
  emulation, not a claim that the application is a browser and not a secret; the value is not logged
  as one, and there is no captcha solver, cookie harvesting or block bypass.
- Source and target: the protocol has no source-language field. Every request sends
  `targetLang=auto`; the target is sent in `statLang` and `locale`. An explicit source is validated
  through `Languages::toServiceCode()` but never sent; `auto` is accepted. The endpoint detects the
  source and returns it in `from`. An unsupported source or target finishes with
  `UnsupportedLanguage` before any request.
- Languages: see §4.8. The service declares the observed 71-code catalogue with the overrides
  `zh-Hans`/`zh-Hant` → `zh`, `nb` → `no`, `pt-BR` → `pt`, and unchanged `he`; `pt-PT` is not
  declared and `closest()` maps it to `pt-BR`. `yandexWebCodeOf()` is the single fix point; no
  `LanguageInfo` column is added.
- Chunking and pacing: at most 5000 UTF-16 code units per request via `TextChunker::split`,
  sequential chunks inside one `QueuedWebService` slot, a 750 ms pause, edge whitespace removed
  before the request and restored at the joints, whitespace-only parts not sent, and a failed chunk
  failing the whole reply without a partial result. Both values are conservative assumptions, not
  measured limits; the pause follows `free-endpoints.md` §8.
- Redirects: `SameOriginRedirectPolicy` on every request; a cross-origin redirect is refused, so the
  text cannot silently move to another host.
- Response: a JSON array whose first element is an object. `text` is required and is the
  translation; `from` is mapped through `Languages::fromServiceCode()` into `detectedSourceLang`.
  `to`, extra fields and a second element are tolerated and ignored. A missing or unknown `from`
  leaves `detectedSourceLang` empty and is not an error. An empty array, a non-object first element,
  a bare JSON object without a recognised error, a JSON string, malformed JSON, or a
  missing/whitespace-only `text` is `BadResponse`.
- Errors: the body is classified before the HTTP status and also for 2xx responses (a 200 with an
  error body is not a success).

  | Condition | `TranslationError` |
  |---|---|
  | a rate-limit body (`rate limit`, `too many requests`, `quota`, `status code: 429`/`403`) | `RateLimited` |
  | HTTP 403/429 without a recognised body | `RateLimited` |
  | HTTP 413 | `TooLong` |
  | HTTP 5xx without a recognised body | `Network` |
  | an HTML page, a captcha/blocked body, or a JSON `error` | `ServiceUnavailable` |
  | malformed JSON, a missing/whitespace-only `text`, an empty/non-object response, an unknown non-2xx status | `BadResponse` |
  | a network error | `Network` |
  | timeout / `abort()` | `Timeout` / `Cancelled` |

  Messages are fixed literals and never contain the text, the body or the URL; network errors use
  `NetworkManager::describeNetworkError(request, false)`, never `QNetworkReply::errorString()`.
- Tests: `tst_yandexwebparser` (saved fixtures), `tst_yandexwebservice` (a local `QTcpServer`), the
  `yandex-web` branch in `tst_languages`, and the `Yandex` group in `tst_settingsdialog`. CTest never
  contacts the real endpoint; a live smoke is manual only and is recorded as not performed with the
  reason, never as passed.

### 4.7.6. `BingWebService` — unofficial Bing web endpoint

`BingWebService` implements the unofficial `www.bing.com` translator endpoint. Its id is `bing-web`,
its display name is `Bing`, and it needs no key (`isConfigured() == true`); it is an ordinary
registered provider like Yandex (§4.7.5). There is no key or URL field and no `[bing]` settings
group; `applySettings()` only clears the token cache and no `AppSettings`/INI key is added.
`AppController` registers it third, after Yandex.

Handshake:

```
GET https://www.bing.com/translator
Accept: text/html

POST https://www.bing.com/ttranslatev3?isVertical=1&IG=<IG>&IID=<IID>
Content-Type: application/x-www-form-urlencoded
Accept: application/json
Cookie: MUID=<MUID>

text=<text>&fromLang=<source>&to=<target>&token=<token>&key=<key>&isAuthv2=true&tryFetchingGenderDebiasedTranslations=true
```

- Token page: the parser extracts the first `IG:"..."`, the first `data-iid="..."`,
  `params_AbusePreventionHelper = [key,"token",lifetimeMs];`, and the optional `"muid"`, `"sid"` and
  `"tid"` values with tolerant string searches; it is not an HTML parser and never executes
  JavaScript. The helper key may be a JSON number, so its digits are preserved rather than formatted
  through a double. A page without the required markers is `ServiceUnavailable` with a fixed message
  and no POST.
- Body: `application/x-www-form-urlencoded`, not multipart; the seven fields above in that order, with
  every name and value percent-encoded as UTF-8. The 2026-11-09 observation returned a translation
  for the urlencoded form and `{"statusCode":205,"errorMessage":""}` for multipart with the same
  fields. `SameOriginRedirectPolicy` is set on both requests, so a cross-origin redirect is refused.
- Browser User-Agent: a fixed desktop Chrome string is set on the Bing requests only, after
  `NetworkManager::makeRequest()`. `AppInfo::userAgent()` and every other service keep the application
  User-Agent. This is protocol emulation, not a claim that the application is a browser and not a
  secret; no captcha solver, headless browser, cookie harvesting or block bypass is used.
- `MUID`: the value from the GET's `Set-Cookie` is preferred; the page's `muid` is the fallback. Both
  requests set `CookieLoadControlAttribute` and `CookieSaveControlAttribute` to `Manual`, so the
  shared `QNetworkAccessManager` cookie jar is never read or written, and the POST sends exactly one
  explicit `Cookie: MUID=...` header. A missing MUID, or a value containing a control character, is
  `ServiceUnavailable` before the POST.
- Cache: the token and its `MUID` are stored together per service instance for the lifetime reported
  by the page (3600000 ms in the observed page; a missing or invalid value falls back to that
  constant). The cache is never persisted to the INI or the log, and `applySettings()` clears it.
- Refresh: HTTP 401 or a JSON body with `statusCode` 401 triggers exactly one token refresh and one
  retry of the same chunk; a second 401 is `RateLimited` without a third request. A 403 is a block,
  not a token rejection: `RateLimited`, no refresh. The test asserts the exact GET/POST counts.
- Chunking and pacing: at most 5000 UTF-16 code units per request via `TextChunker::split`,
  sequential chunks inside one `QueuedWebService` slot, a 1000 ms pause between every request to the
  host (including GET→POST and the refresh), edge whitespace removed before the request and restored
  at the joints, whitespace-only parts not sent, and a failed chunk failing the whole reply without a
  partial result. Both values are conservative named assumptions, not measured limits.
- Languages: see §4.8. `auto` is sent as `auto-detect`; an explicit source and the target are mapped
  to Bing's codes, and an unmapped code finishes with `UnsupportedLanguage` before any request.
- Response: a JSON array; the first element with a non-empty `translations` array is used,
  `translations[].text` values are joined in order, and `detectedLanguage.language` is mapped through
  `Languages::fromServiceCode()` into `detectedSourceLang`. `to`, `usedLLM`, extra fields and a second
  element are tolerated and ignored. A malformed document, a non-array root, an empty array, no
  translations, a non-object translation, or a missing/non-string/empty `text` is `BadResponse`.
- Errors: the body is classified before the HTTP status and also for 2xx responses (a 200 with an
  error body is not a success).

  | Condition | `TranslationError` |
  |---|---|
  | a second 401 (HTTP or body `statusCode`) in the same reply | `RateLimited` |
  | HTTP 403/429, a body `statusCode` 403/429, or a rate-limit body | `RateLimited` |
  | HTTP 413 or a body `statusCode` 413 | `TooLong` |
  | HTTP 5xx without a recognised body, or a body `statusCode` 5xx | `Network` |
  | an HTML page, a missing token marker, a missing MUID, a blocked body, or another provider error object (including one with only an `errorMessage`) | `ServiceUnavailable` |
  | malformed JSON, an empty array, a missing/empty `translations` array or `text`, or an unknown non-2xx status | `BadResponse` |
  | a network error | `Network` |
  | timeout / `abort()` | `Timeout` / `Cancelled` |

  Messages are fixed literals and never contain the text, the page, the body, the URL, the token, the
  key or the cookie; network errors use `NetworkManager::describeNetworkError(request, false)`, never
  `QNetworkReply::errorString()`.
- Tests: `tst_bingwebparser` (saved fixtures), `tst_bingwebservice` (a local `QTcpServer`), the
  `bing-web` rows in `tst_languages`, and the `Bing` group in `tst_settingsdialog`. CTest never
  contacts the real endpoint; a live smoke is manual only and is recorded as passed or as not
  performed with the reason (captcha, HTML change or block).

### 4.7.7. `ReversoService` — unofficial Reverso endpoint

`ReversoService` implements the unofficial `cps.reverso.net` endpoint. Its id is `reverso`, its
display name is `Reverso`, and it needs no key (`isConfigured() == true`); it is an ordinary
registered provider like Bing (§4.7.6). There is no key or URL field and no `[reverso]` settings
group; `applySettings()` is empty and no `AppSettings`/INI key is added. `AppController` registers
it last, after Mozhi.

Request:

```
POST https://cps.reverso.net/api2/TranslateText
Content-Type: application/json
Accept: application/json

{"source":"<text>","direction":"<source>-<target>","deviceId":"0","uiLang":"en","origin":"chromeextension","accessToken":"","appId":"0"}
```

- Body: a JSON object serialized with `QJsonDocument::Compact`; all seven values are strings, and
  `deviceId`/`appId` are `"0"`, not the numbers `0`. `source` is the chunk text and `direction` is
  the language pair. The serializer writes UTF-8, so spaces and non-ASCII text stay readable inside
  the string. `QJsonObject` does not preserve insertion order; nothing depends on byte order.
- Browser User-Agent: a fixed desktop Chrome string is set on the Reverso request only, after
  `NetworkManager::makeRequest()`. `AppInfo::userAgent()` and every other service keep the
  application User-Agent. This is protocol emulation, not a claim that the application is a browser.
  No cookie is read or written and no `Cookie` header is sent; a cross-origin redirect is refused
  with `SameOriginRedirectPolicy`.
- Languages: see §4.8. Only `en`, `fr`, `de`, `es`, `it` and `ru` are supported; the internal codes
  equal Reverso's codes, so there is no override table, and the six languages form a full
  cross product of 36 directions. `auto` is not supported: it finishes with `UnsupportedLanguage`
  and the message `Reverso needs an explicit source language; choose one instead of Auto-detect`
  before any request. Any unmapped code also finishes with `UnsupportedLanguage` before any request.
- Chunking and pacing: at most 5000 UTF-16 code units per request via `TextChunker::split`,
  sequential chunks inside one `QueuedWebService` slot, a 600 ms pause between every request to the
  host, edge whitespace removed before the request and restored at the joints, whitespace-only parts
  not sent, and a failed chunk failing the whole reply without a partial result. Both values are
  conservative named assumptions, not measured limits; the document gives no Reverso-specific value.
- Response: a flat JSON object. `error == true` or `success == false` is an error even with HTTP 200,
  so the body is classified before the status. `success == true` without a non-empty string
  `translation` is `BadResponse`. `directionFrom` is mapped through
  `Languages::fromServiceCode("reverso", ...)` into `detectedSourceLang`; `directionTo` is parsed and
  exposed for the tests but does not change the result. A missing or non-string direction is not a
  failure, and extra fields (`error`, `id`, provider extras) are tolerated.
- Errors: `ReversoParser::parseErrorBody()` recognises an HTML page, a provider error object and a
  plain-text rate-limit/block body; HTTP 401/403/429 are `RateLimited`, 413 is `TooLong`, 5xx is
  `Network`, and any other non-2xx status is `BadResponse`. Messages are fixed literals and never
  contain the text, the body, an HTML page or the URL; the only variable text is the short provider
  `message` after the length, markup and control-character check, and it may reach `errorMessage` but
  is never logged. The log has only fixed literals, the internal language codes, the safe `direction`,
  the HTTP status and the elapsed time.
- Tests: `tst_reversoparser` (saved fixtures), `tst_reversoservice` (a local `QTcpServer`), the
  `reverso` rows in `tst_languages`, and the `Reverso` group in `tst_settingsdialog`. CTest never
  contacts the real endpoint; a live smoke is manual only and is recorded as passed or as not
  performed with the reason (block, a rejected pair, or no live run).

### 4.7.8. `DuckDuckGoService` — token-gated frontend (user decision, 2026-11-15)

`DuckDuckGoService` implements the frontend route recorded in `doc/free-endpoints.md` §11. Its id is
`duckduckgo`, its display name is `DuckDuckGo`, and it needs no key (`isConfigured() == true`).

- The service first fetches `https://duckduckgo.com/?q=translate` with a browser User-Agent and reads
  the `vqd="..."` token from the HTML, then posts the raw chunk to
  `https://duckduckgo.com/translation.js?vqd=<token>&query=translate&to=<code>[&from=<code>]` with
  `Content-Type: application/json`; the response is `translated` plus `detected_language`.
- No cookies are sent; the token is cached until a `403` refreshes it once per reply, and a second
  `403` is `RateLimited`.
- 900 UTF-16 code units per chunk and a 1000 ms pause are named assumptions (the observed body limit
  is between 986 and 2006 characters).
- Errors are body-first (`invalid_text` → `TooLong`, `invalid_to` → `UnsupportedLanguage`,
  `403`/`429` → `RateLimited`, `5xx` → `Network`, HTML/unknown → `ServiceUnavailable`, malformed →
  `BadResponse`), redirects are same-origin, and logs and messages contain neither the text nor the
  token or URL.
- Tests: `tst_duckduckgoparser`, `tst_duckduckgoservice`, the `duckduckgo` rows in `tst_languages`,
  and the `DuckDuckGo` group in `tst_settingsdialog`. CTest never contacts the real endpoint.

### 4.7.9. `LibreTranslateService` — a user-provided server (user decision, 2026-11-15)

`LibreTranslateService` implements the HTTP client for a LibreTranslate server. Its id is
`libretranslate`, its display name is `LibreTranslate`; the base URL is empty by default, so
`isConfigured()` is false until the user enters a server; the optional key does not affect it.

- Request: `POST <base>/translate` with the JSON body `q`, `source`, `target` and `api_key` when set;
  the response is `translatedText` and optional `detectedLanguage.language`/`confidence`;
  `source:"auto"` is supported. `Accept-Language: en` keeps error bodies English so `Auth` is
  classified on any system locale.
- The base URL is a base `http(s)` URL without credentials, a query or a fragment; a path prefix is
  kept. The key is stored as a secret through `SecretProtector` and sent only to the configured
  server.
- 51 language codes (49 direct, `fil`→`tl`, `pt-PT`→`pt`); a server with fewer models rejects a pair
  and maps to `UnsupportedLanguage`.
- 5000 UTF-16 code units and a 500 ms pause are named assumptions; the server's limits are its own
  configuration.
- Errors: `Auth` by a key/permission body (status fallback 401/403), `RateLimited` on 429/rate-limit,
  `TooLong` on 413/414, `Network` on 5xx, `ServiceUnavailable` on HTML/unknown, `BadResponse` on
  malformed or empty text; same-origin redirects; logs and messages contain neither the text, the
  body, the URL nor the key.
- Licence: the server is AGPL-3.0; QTranslate ships only the client.
- Tests: `tst_libretranslateparser`, `tst_libretranslateservice`, the `libretranslate` rows in
  `tst_languages`, and the `LibreTranslate` group in `tst_settingsdialog`. CTest never contacts a real
  server.

### 4.8. Languages — `languages`

The program uses its own language codes internally (`en`, `ru`, `de`, `pt-BR`, `zh-Hans`…).
Services map them to their own codes:

| Internal | Google | DeepL source | DeepL target | MyMemory |
|---|---|---|---|---|
| `en` | `en` | `EN` | `EN-US` (configurable: `EN-GB`) | `en` |
| `pt-BR` | `pt` | `PT` | `PT-BR` | `pt-BR` |
| `zh-Hans` | `zh-CN` | `ZH` | `ZH-HANS` | `zh-CN` |
| `zh-Hant` | `zh-TW` | `ZH` | `ZH-HANT` | `zh-TW` |
| `ru` | `ru` | `RU` | `RU` | `ru` |
| `he` | `iw` | `HE` | `HE` | `he` |
| `nb` | `no` | `NB` | `NB` | `no` |
| `fil` | `tl` | — | — | `tl` |

MyMemory follows Google's catalogue and takes the internal ISO 639-1/RFC 3066 code, except for a
small override table: `zh-Hans` → `zh-CN`, `zh-Hant` → `zh-TW`, `nb` → `no`, `fil` → `tl`; the
other codes, including `he`, are sent unchanged. The mapping is a branch plus this override table in
`languages.cpp`; there is no per-service `LanguageInfo` column or field.

Mozhi reuses the Google column: `zh-Hans` → `zh-CN`, `zh-Hant` → `zh-TW`, `he` → `iw`, `jv` → `jw`,
`nb` → `no`, `fil` → `tl`, `pt-BR` → `pt`. `mozhiCodeOf()` returns `info.google` and is the single
fix point if an engine later needs a different code. No `LanguageInfo` column is added, and the
table's columns are unchanged.

Yandex web keeps the internal ISO 639-1 code and declares only the codes of its observed
71-language catalogue, with the overrides `zh-Hans`/`zh-Hant` → `zh`, `nb` → `no`, `pt-BR` → `pt`;
`he` is already sent as `he`, unlike Google/Mozhi's `iw`. `pt-PT` is deliberately not declared (one
Portuguese code; `closest()` maps `pt-PT` to `pt-BR`). `yandexWebCodeOf()` is the single fix point,
and no `LanguageInfo` column is added or table column changed. A detected `zh` reverses to
`zh-Hans` (the first table match), `no` to `nb`, `pt` to `pt-BR`; `zh-Hant` is a known limitation
because it is sent as `zh`, so Traditional Chinese is served as Simplified.

Bing web uses the observed code catalogue of its upstream plugin, with `auto` sent as
`auto-detect` and the overrides `pt-BR` → `pt`, `pt-PT` → `pt-PT`, `sr` → `sr-Cyrl`, `nb` → `nb`;
`zh-Hans`, `zh-Hant`, `he`, `fil`, `jv`, `hmn` and `sm` are sent unchanged. A detected `pt`
reverses to `pt-BR`, and `sr-Cyrl`/`sr-Latn` to `sr`. Codes outside the catalogue (for example
`ceb`, `kk`, `pa`, `haw`) are not declared. `bingWebCodeOf()` is the single fix point, and no
`LanguageInfo` column is added or table column changed.

Reverso declares only the six languages of its upstream mapper: `en`, `fr`, `de`, `es`, `it` and
`ru`. The internal codes equal the service codes, so `reversoCodeOf()` has no override table and
returns the code only for those six, `nullptr` otherwise. `auto` is not supported: the service
returns `UnsupportedLanguage` with a message telling the user to choose an explicit source language
before any request. The six languages form the full 36-direction cross product, and `direction` is
`<source>-<target>`. No `LanguageInfo` column is added and the table's columns are unchanged.

DuckDuckGo reuses the observed Bing column: `duckDuckGoCodeOf()` returns `bingWebCodeOf()` and adds
`es` through `kDuckDuckGoExtraCodes`, because the observed Bing table lacks Spanish. `auto` is sent
by omitting `from`, and a detected `pt` reverses to `pt-BR` through the ordinary table scan; codes
outside the Bing catalogue (for example `ceb`, `kk`, `pa`, `haw`) are not declared. `es` is missing
from `kBingWebCodes`, so `bing-web` itself does not offer Spanish — a known gap.

LibreTranslate declares the 51 codes observed from `/languages`, with `fil`→`tl` and `pt-PT`→`pt`;
the reverse scan maps `tl` to `fil` and `pt` to `pt-PT`. `auto` is sent literally as `source:"auto"`.
An internal code without a LibreTranslate code is rejected as `UnsupportedLanguage` before any
request. `libreTranslateCodeOf()` is the single fix point.

LanguageTool declares 30 internal codes mapped to its `longCode` values, for example `en` → `en-US`,
`de` → `de-DE`, `ru` → `ru-RU`, `zh-Hans` → `zh-CN`, `fil` → `tl-PH`. `languageToolCodeOf()` is the
single mapping point. `auto` is supported by the service and sent literally as `language=auto`; it is
not part of the explicit language list. `zh-Hant`, `hi`, `ko`, `tr`, `vi`, `sr`, `cs` and `hu` are not
declared because LanguageTool does not support them. No `LanguageInfo` column is added.

The module stores a table `{code, English name, native name, service codes}`
(about 110 Google languages, of which about 35 are available in DeepL) and provides functions in the
`Languages` namespace:

- `toServiceCode(serviceId, code, direction)` — empty string if the service does not support the language;
- `fromServiceCode(serviceId, serviceCode, direction)` — case-insensitive; first the code for the requested
  direction, then the other one (DeepL `EN-US` as source, `PT` as target), then synonyms
  (Google `he`/`jv`/`zh`, DeepL `EN-GB`); unknown code — empty string. Reverse
  conversion is needed for `detectedSourceLang`;
- `supported(serviceId, direction)` — language lists for services and `LanguageComboBox`;
- `closest(serviceId, code, direction)` — nearest supported code: exact, then a language of the same
  base (`pt-BR`/`pt-PT`, `zh-Hans`/`zh-Hant`), system, `en`, first available;
- `displayName(code)` — UI name, marked with `QT_TRANSLATE_NOOP` (context `Languages`) for
  localization in old plan stage 8; `englishName(code)` — stable English name for LLM prompts, not
  dependent on the UI language; `nativeName(code)` — native name (tooltip in the list);
- `autoCode()` — `"auto"`; `forLocale(QLocale)` / `systemLanguage()` — system language considering
  script and region (`zh-Hans`/`zh-Hant`, `pt-BR`/`pt-PT`, Nynorsk → `nb`), otherwise `en`.
- The `llm` service uses internal language codes and the full Google catalogue: LLM does not require
  a separate code table, and `englishName()` gives the model an unambiguous language name.

Service language lists differ (DeepL has fewer). `LanguageComboBox` shows only
the languages supported by the selected service; when the service changes, `AppController` replaces the current language via
`Languages::closest` (for example, `pt` → `pt-BR`, `fil` → system/`en`). "Auto-detect" always remains
the source language.

### 4.9. `TranslationManager`

A facade over the services that `AppController` and the UI work with.

```cpp
class TranslationManager : public QObject {
    Q_OBJECT
public:
    enum class Channel { MainWindow, Popup, InPlace };

    void registerService(TranslationService *service);   // takes ownership; the first is active
    QList<TranslationService *> services() const;
    TranslationService *service(const QString &id) const;
    TranslationService *activeService() const;
    void setActiveService(const QString &id);
    void setMaxLength(int length);                         // 20,000 by default; from settings — old plan stage 5
    QString fallbackService() const;                       // translation/fallbackService
    void setFallbackService(const QString &id);            // trimmed, lowercased; clears the cache

    // channel — the request "channel": Popup, MainWindow, or InPlace.
    // A new request in the same channel cancels the previous incomplete one.
    TranslationReply *translate(const TranslationRequest &req, Channel channel);
    void cancel(Channel channel);
    void cancelAll();                                      // on program exit (§5.6)
signals:
    void activeServiceChanged(const QString &id);
};
```

The manager keeps only a `QPointer` to the current reply of each channel: the caller owns the reply.
`translate()` first checks the cache, then wraps the service reply in a `Reply` (caching, the
retry to the additional language and the one-hop fallback); the manager's interface does not change.
A cancelled reply arrives at the caller with `Cancelled`, and the UI does not show it.

Responsibilities:

1. **Cancelling stale requests.** The user pressed Ctrl+Q, did not wait, and selected other text —
   the first request is cancelled, its result will not appear on top of the new one. Channels are independent:
   a translation in the main window does not cancel the popup.
2. **Smart choice of the translation language.** There are two languages in settings: the primary (for example, `ru`) and
   the additional (`en`). If the source language is "auto" and the service determines that the text is already in the primary
   language, the request is automatically repeated with translation to the additional language. So one key
   works both ways: English → Russian and Russian → English.
3. **Cache.** LRU of 200 entries, key — `serviceId|src|dst|text`. Re-translating the same
   fragment is instant and does not consume DeepL quota. The cache is in memory only.
4. **Checks before the network.** Empty text (`EmptyText`), exceeding `maxLength` (`TooLong`) and an
   unconfigured service (`Auth`) — no request is made. `EmptyText` and `TooLong` are finished
   asynchronously through `TranslationReply::createFinished`; the unconfigured case goes through the
   managed `Reply` (`startWithError()`), so the fallback below can still apply.

MyMemory, Mozhi, Yandex web, Bing web and Reverso are registered like the other providers.
`AppController` registers the services in the user-visible order Google, Yandex, Bing, DeepL,
OpenAI-compatible, MyMemory, Mozhi, Reverso, and activates any configured `translation/service` id
that names a registered service.

The fallback is a `TranslationManager` policy, not a service feature: one configured service
(`translation/fallbackService`, empty = no fallback) is tried once when the primary reply fails with a
retryable error. `fallbackFor()` resolves the id at failure time, so a fallback change made while the
primary is in flight is honoured; it returns no fallback for an empty id, an unregistered id or the
reply's own service. The
retryable triggers are `Auth`, `QuotaExceeded`, `RateLimited`, `ServiceUnavailable`, `Network` and
`Timeout`; success, `EmptyText`, `TooLong`, `UnsupportedLanguage`, `Cancelled` and `BadResponse` never
fall back. The pre-request `Auth` path (an unconfigured primary) goes through the same managed
`Reply`, so "DeepL without a key → free service" works. A successful fallback keeps its own
`serviceId` in the result and is cached under the primary's cache key; a failed fallback logs the
error kind and returns the primary error. A reply retries at most once (no second hop, no loop), and
the fallback never gets the smart secondary-language retry. `setFallbackService()` clears the cache
on a change. `clearCache()` also increments a
cache generation that each reply captures, so a result arriving after the clear is not stored; a
running fallback is not aborted. The log
names the service and the error kind only — never the text, the URL, the body or the key.

#### Proofreading — `ProofreadingManager`

The checking mode has a parallel manager in `core/proofreadingmanager`. It owns the
`ProofreadingService` registry (first registered becomes active) and two request channels,
`Window` (the separate checking window) and `InPlace` (external selection); a new request cancels
only the unfinished reply of the same channel. It returns a caller-owned `ProofreadingReply` with
the same semantics as `TranslationReply` (`finished()` outside `check()`, `abort()` → `Cancelled`),
and it performs the pre-network refusals in this order: empty text, no active provider, unconfigured
provider (`Auth`), and an unsupported language. There is no online gate: enabling text checking is
the only consent. The manager has no cache and no fallback. Logs carry only the provider id, channel, language, category
count, error kind and elapsed time — never the checked text or an issue message.

`LanguageToolService` derives from `ProofreadingService` and uses `RequestQueue` (the queue shared
with the translation HTTP services). It POSTs `text`, `language` and `enabledOnly=false` to
`https://api.languagetool.org/v2/check` or the self-hosted `proofreading/endpoint`, without any
credentials. It paces at 3000 ms on the public host and 500 ms on a custom host, splits at 20 000
UTF-16 units with `TextChunker::splitWithOffsets()`, shifts each chunk's issue offsets, filters the
four categories client-side (an empty list means all four), sorts and de-duplicates the merged list,
and maps HTTP 401/403 to `Auth`, 413 to `TooLong`, 429 to `RateLimited`, 5xx to `Network`, and other
statuses or malformed bodies to `BadResponse`/`ServiceUnavailable` with fixed messages.

### 4.10. Network and proxy — `NetworkManager`

Owns the application's single `QNetworkAccessManager`.

```cpp
enum class ProxyMode { None, System, Manual };
enum class ProxyType { Http, Socks5 };

struct ProxySettings {
    ProxyMode mode = ProxyMode::System;
    ProxyType type = ProxyType::Http;
    QString host;
    quint16 port = 0;
    bool authEnabled = false;
    QString user;
    QString password;
};

class NetworkManager : public QObject {
    Q_OBJECT
public:
    QNetworkAccessManager *nam();
    void applyProxy(const ProxySettings &p);
    const ProxySettings &proxySettings() const;
    QNetworkRequest makeRequest(const QUrl &url) const;   // timeout, User-Agent, HTTP/1.1
    // Proxy test without saving: a temporary QNAM with the given parameters
    void testProxy(const ProxySettings &p, const QUrl &url,
                   std::function<void(bool ok, const QString &message)> cb);
    QString describeNetworkError(QNetworkReply *reply, bool includeDetails = true) const;
};
```

Mapping to Qt:

| Mode / type | Implementation |
|---|---|
| No proxy | `QNetworkProxy::NoProxy` |
| System | `QNetworkProxyFactory::setUseSystemConfiguration(true)` (WinINet/WPAD, PAC) |
| HTTP | `QNetworkProxy::HttpProxy`; for https addresses Qt creates the `CONNECT` tunnel itself |
| SOCKS5 | `QNetworkProxy::Socks5Proxy`; DNS names are resolved on the proxy side |

Login and password are set directly in `QNetworkProxy`. `proxyAuthenticationRequired` does not show a
dialog: if credentials are present, they are sent once; a repeated request is rejected. Proxy
errors (`ProxyAuthenticationRequiredError`, `ProxyConnectionRefusedError`, `ProxyNotFoundError`,
`ProxyTimeoutError`, etc.) are converted into short "Proxy authentication failed" /
"Proxy connection failed" messages via `describeNetworkError`; other errors keep the Qt text. For
Cloud URLs with a key, `includeDetails = false` leaves only the generic "Network error".

After `applyProxy`, `nam->clearConnectionCache()` is called so that already open keep-alive
connections do not continue bypassing the new proxy. `testProxy` uses the same temporary QNAM,
the same timeout/User-Agent, and considers any HTTP response a success (except `407 Proxy Authentication
Required`); in the UI, the test goes to `https://www.gstatic.com/generate_204`. Previously,
`https://translate.googleapis.com/` was used, which responds with `404`, and the test incorrectly considered a working
proxy to be faulty.

**On "HTTPS proxies" (decision made).** An HTTPS proxy in the project means an HTTP proxy
through which https requests go (a `CONNECT` tunnel). There is no separate type for this: the `Http`
type serves both http and https addresses. A proxy with a TLS connection *to the proxy itself* is not supported by
`QNetworkProxy`, and the project does not need it.

Qt does not support SOCKS4; only SOCKS5 is offered in the UI.

Common request parameters: `setTransferTimeout(10 000 ms)` (configurable), a persistent
`User-Agent: qtranslate/<version>`, HTTPS only.

**HTTP/1.1 for free Google.** Qt 6.12 negotiates HTTP/2 by default, and
`translate.googleapis.com/translate_a/single` in our tests consistently responded to such requests with
`HTTP 429`, although the same GET/POST over HTTP/1.1 (curl, .NET) passed. Therefore `makeRequest()` sets
`QNetworkRequest::Http2AllowedAttribute = false`; after this, gtx translates without 429. Requests to all
services go over HTTP/1.1 — this does not matter for DeepL, and the behavior of free Google
becomes predictable. The regression is checked in `tst_networkmanager::requestsUseHttp11`.

**State at old plan stage 8.** `applyProxy`, `testProxy`, proxy authorization/error handling, and
`describeNetworkError` are implemented. Modes `None`/`System`/`Manual`, types HTTP/SOCKS5; after changing the
proxy, the connection cache is reset. The proxy is applied at startup and when settings are saved.
The system mode and manual HTTP proxy were tested on a real proxy `127.0.0.1:2080`.

### 4.11. Settings — `AppSettings` and `SettingsStore`

`AppSettings` is a plain value structure with all parameters (nested groups `general`,
`hotkeys`, `translation`, `google`, `deepl`, `mozhi`, `llm`, `proofreading`, `network`, `popup`, `mainWindow`,
and `settingsVersion`). `SettingsStore` loads and saves it and reports changes:

```cpp
class SettingsStore : public QObject {
    Q_OBJECT
public:
    explicit SettingsStore(QObject *parent = nullptr);
    SettingsStore(const QString &filePath, const SecretCodec &codec,
                  QObject *parent = nullptr);
    static QString defaultFilePath(const QString &applicationDir,
                                   const QString &appDataDir);
    const AppSettings &current() const;
    void setSecretCodec(const SecretCodec &codec);
    void load();
    void save(const AppSettings &s);       // writes to disk and emits changed
signals:
    void changed(const AppSettings &oldS, const AppSettings &newS);
};
```

The settings window edits a **copy** of `AppSettings`; on "OK" it passes it to `save()`.
`AppController` compares the old and new values and applies only what changed
(re-registers hotkeys, changes languages, autostart, etc.).

Storage: an INI file via `QSettings`.

- Normal mode: `%APPDATA%\qtranslate\qtranslate.ini`.
- Portable mode: if `qtranslate.ini` is next to the exe, it is used. The path is chosen by the
  pure `SettingsStore::defaultFilePath(applicationDir, appDataDir)`, so the rule is tested
  without writing next to the test exe.

`organizationName` is not set (§4.1), so the default `QSettings` is not suitable for this.
`SettingsStore` opens the INI by an explicit path — `QSettings(path, QSettings::IniFormat)`. The
`general` group in the INI is called `[app]`: `QSettings` has reserved the name `[General]` for top-level
keys and otherwise escapes the group as `[%General]`.

Secrets (API keys, proxy password) are stored encrypted via Windows DPAPI
(`CryptProtectData`, tied to the user account) in base64. The
`platform/secretprotector` module provides `protect(QString) → QByteArray` and
`unprotect(QByteArray) → QString`. `SettingsStore` does not know WinAPI: the application passes it a
`SecretCodec` of two `std::function`s; without a codec, secrets are not written at all (in plain text —
never). If decryption fails (the file was moved to another machine), the field is considered empty.

File keys:

| Key | Type | Default |
|---|---|---|
| `app/autostart` | bool | `false` |
| `app/startMinimized` | bool | `true` |
| `app/uiLanguage` | string | `system` (`system`, `en`, `ru`, `es`, `de`, `fr`, `pt-BR`, `it`, `pl`, `uk`, `tr`, `zh-Hans`, `ja`, `ko`, `ar`, `hi`) |
| `app/restoreClipboard` | bool | `true` |
| `app/herdrCopyWithShift` | bool | `true` (Windows) |
| `hotkeys/popup` | QKeySequence (portable text) | `Ctrl+Q` |
| `hotkeys/replaceSelection` | QKeySequence | `Ctrl+Shift+Q` |
| `hotkeys/mainWindow` | QKeySequence | `Ctrl+W` |
| `hotkeys/showMainWindow` | QKeySequence | empty |
| `hotkeys/pauseInFullscreen` | bool | `true` |
| `translation/service` | string | `google` |
| `translation/sourceLang` | string | `auto` |
| `translation/primaryLang` | string | system language |
| `translation/secondaryLang` | string | `en` (or `ru` if the system language is English) |
| `translation/maxLength` | int | `20000` |
| `translation/autoTranslateDelayMs` | int | `700` (0 — off) |
| `translation/fallbackService` | string | empty; `yandex-web`, `bing-web`, `mymemory`, `mozhi`, `reverso`, `duckduckgo` or `libretranslate` |
| `google/mode` | `free` \| `cloud` | `free` |
| `google/apiKey` | secret | empty |
| `deepl/mode` | `api` \| `free-web` | `api`; the old `translation/service=deepl-web` migrates to `deepl` + `free-web` |
| `deepl/apiKey` | secret | empty |
| `deepl/englishVariant` | `EN-US` \| `EN-GB` | `EN-US` |
| `mozhi/instance` | string | `https://mozhi.adminforge.de`; a base `http`/`https` URL without credentials, a query or a fragment; trailing slashes are removed |
| `mozhi/engine` | `google` \| `deepl` \| `duckduckgo` \| `libretranslate` \| `mymemory` \| `reverso` \| `yandex` | `google` |
| `libretranslate/baseUrl` | string | empty (not configured); a base `http`/`https` URL without credentials, a query or a fragment |
| `libretranslate/apiKey` | secret | empty; only for a hosted server that requires a key |
| `llm/baseUrl` | string | `https://openrouter.ai/api/v1` |
| `llm/apiKey` | secret | empty |
| `llm/model` | string | `openrouter/free` |
| `proofreading/enabled` | bool | `false` |
| `proofreading/provider` | string | `languagetool` |
| `proofreading/language` | string | `auto`; a LanguageTool-supported code or `auto` |
| `proofreading/endpoint` | string | empty; a full self-hosted `http(s)` check URL, or empty for the public API |
| `proofreading/categories` | string list | `spelling,grammar,punctuation,style`; empty means all |
| `proofreading/hotkey` | QKeySequence | empty; check the selection and show the popup result |
| `proofreading/replaceHotkey` | QKeySequence | empty; check and replace the selection immediately |
| `network/proxyMode` | `none` \| `system` \| `manual` | `system` |
| `network/proxyType` | `http` \| `socks5` | `http` |
| `network/proxyHost`, `proxyPort` | string, int | — |
| `network/proxyAuth`, `proxyUser` | bool, string | — |
| `network/proxyPassword` | secret | — |
| `network/timeoutMs` | int | `10000` |
| `popup/width`, `popup/height`, `popup/autoCloseOnFocusLoss` | — | `460`, `260`, `true` |
| `mainWindow/geometry`, `mainWindow/state` | QByteArray | — |

`settingsVersion` is written to the file; when the format changes, migration is performed in `SettingsStore::load()`.

The `[mozhi]` group was added without a version bump: `settingsVersion` stays `1`, an old file
without the group loads the defaults and is not rewritten, and an invalid instance or engine is
replaced by the default with a fixed warning that does not echo the typed value.

`translation/fallbackService` was added the same way: `settingsVersion` stays `1`, and the value is
trimmed and lowercased. Empty means no fallback; an unknown id is replaced by empty with a fixed
warning that does not echo the typed value. The settings dialog's **Fallback service** row on the
Translation page lists the seven no-key web services in provider order (Yandex, Bing, MyMemory,
Mozhi, Reverso, DuckDuckGo, LibreTranslate) and is always enabled; the remembered value is kept.
LibreTranslate works only after its base URL is configured. `AppController` applies the key
at startup and on a change and passes those services to the dialog.

`[proofreading]` was added without a version bump too. `provider` is trimmed and lowercased and must
be in `proofreadingProviderIds()` (`languagetool` or `llm`); `language` must be `auto` or
a known code; `endpoint` must be an absolute `http(s)` URL with a host and without user info, query
or fragment (empty is valid and means the public API); `categories` is split on commas, trimmed,
lowercased and normalized to the known four in canonical order, and an empty or unknown list becomes
all four. Invalid values fall back with fixed warnings that do not echo the typed value. There is no
`apiKey`/`username`: the first version sends no credentials, and an old unknown key is simply
ignored.

### 4.12. Autostart — `Autostart`

```cpp
namespace Autostart {
    QString commandForExecutable(const QString &path);
    bool isEnabled();
    bool setEnabled(bool on);   // false — no access to the registry
    bool sync(bool wanted);     // bring the registry in line with the setting, update the path
    bool isApproved();          // takes StartupApproved into account
}
```

- Entry in `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `qtranslate` =
  `"C:\…\qtranslate.exe" --minimized` (via `QSettings` with `NativeFormat`). Administrator rights
  are not required.
- `sync()` is called on every start: if autostart is enabled and the exe path has changed
  (the program was moved or updated to a different folder), the entry is updated.
- The user can disable autostart in Task Manager — then Windows sets a flag in
  `…\Explorer\StartupApproved\Run`. We do not overwrite it, but only show "disabled in Task Manager"
  in settings.

### 4.13. User interface

#### `TrayIcon`

`QSystemTrayIcon` with a menu:

```
Show window
Check text…
Service ▸  ● Google Translate
           ○ DeepL
───────────
Settings…
Quit
```

- Left click — show/hide the translation window.
- **Check text…** opens the separate, non-modal `ProofreadingWindow`; the item is hidden while
  `proofreading/enabled` is off or no checking provider is registered. It is the only entry point of
  the checking window.
- Icon tooltip: "qtranslate — Ctrl+Q / Ctrl+W" (the current shortcuts).
- `showMessage()` for notifications: autostart error, network error when the window is hidden,
  first launch.
- An unavailable global shortcut is not a tray balloon: `showMessage()` moves the StatusNotifierItem
  into `NeedsAttention`, and a panel that hosts the item (Fly on Astra) hides the icon for the whole
  timeout, 5 s here. The failure goes to the `--verbose` log and to the hint in the settings dialog
  instead (roadmap node `14-hotkey-warning-delivery`).
- If `QSystemTrayIcon::isSystemTrayAvailable()` returns `false`, the main window is always shown
  at startup, and closing the window exits the program.

#### `PopupWindow` (Ctrl+Q)

```
┌──────────────────────────────────────────────┐
│ EN → RU ▾                    Google   📌  ✕   │
├──────────────────────────────────────────────┤
│ Translation of text that can be selected     │
│ and copied…                                  │
├──────────────────────────────────────────────┤
│ ⧉ Copy   ⇄ Open in Main Window               │
└──────────────────────────────────────────────┘
```

- Flags: `Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint` — no taskbar button.
- Created lazily on the first Ctrl+Q and reused to appear without delay.
- Position: at the cursor when the key is pressed (the point is remembered before the selection capture), with
  clamping to `QScreen::availableGeometry()` of the monitor where the cursor is. The pure geometry
  is moved to `core/popupplacement`: the window is first placed bottom-right, reflected at the edge
  left/up, then pressed against the screen.
- Width 460 logical pixels (the setting was added in old plan stage 5). Height adapts to the result text
  up to `min(600, 70% of the work area)`; then scrolling.
- States: "loading" (animated spinner, shown immediately after the selection capture), "result",
  "error" (text and "Retry" button), "no selection" (short hint, closes after
  1.5 s).
- Closing: Esc and ✕ always; focus loss — if not pinned 📌. Pinning applies within
  one invocation and resets on a new Ctrl+Q. The language menu is a temporary popup: while the application
  remains active and another of our windows has not become active, closing the menu does not close the window; a click in
  another program or in the main window closes it. The `popup/autoCloseOnFocusLoss` setting was added in old plan stage 5;
  the behaviour is enabled by default.
- Clicking "Auto → Russian ▾" opens the target language menu; the selection immediately re-translates the saved
  source text. After the result, the detected language is shown in the line.
- "Copy" puts the translation on the clipboard. "Open in Main Window" emits
  `openInMainWindowRequested(request, result)`; `AppController` passes both texts to
  `MainWindow::showTranslation()` without a new request and shows the main window.
- Hiding emits `closed()`; `AppController` cancels the incomplete request of the `Popup` channel so that
  a late response does not appear on top of the next one. A new Ctrl+Q replaces the old request of the same channel.
- Activation: Windows allows the process that received `WM_HOTKEY` to bring the window to the foreground,
  so `activateWindow()` after the hotkey works.

#### `MainWindow` (Ctrl+W)

```
┌───────────────────────────────────────────────────────────┐
│ [Auto ▾]  ⇄  [Russian ▾]          Service: [Google ▾]       │
├─────────────────────────────┬─────────────────────────────┤
│ Source text                 │ Translation (read-only)     │
│                             │                             │
├─────────────────────────────┴─────────────────────────────┤
│ Detected language: English   [Translate Ctrl+Enter] [Copy]│
└───────────────────────────────────────────────────────────┘
```

- Two `QPlainTextEdit`s: source text and translation (read-only).
- Auto-translate while typing with a delay `autoTranslateDelayMs` (0 — off); "Translate" and Ctrl+Enter —
  translate immediately. Pressing again before the response replaces the request (`MainWindow` channel, §4.9).
- ⇄ swaps the languages, moves the translation into the source text field and translates it immediately. If
  the source language is "auto", the new target becomes the detected language of the last translation; while it is
  unknown, the button is disabled.
- Status line: "Translating…", the detected language (when the source is "auto"), errors (in red,
  text from `ui/translationerrortext`). "Copy" is available when there is a translation.
- The service choice shows the active service and is available only when there is more than one service (old plan stage 6).
- The window does not know about services and the network: it emits `translateRequested(request)`, and `AppController`
  calls `TranslationManager` and returns the result via `showTranslationStarted()` /
  `showResult(result)`; the result is shown only if it is the current request of the window.
- `translateText(text)` inserts the text received by the Ctrl+W scenario into the source text field,
  places the cursor at the beginning and starts the translation.
- `showTranslation(request, result)` shows the translation passed from the popup: it sets the
  languages, both texts and the status, but does not start a new request.
- `closeEvent` hides the window to the tray; exit is only from the tray menu.
- Geometry is saved in settings.
- The window is **translation-only**: it contains no checking widget, button, signal or helper. Text
  checking has its own window and mode (below).

#### `ProofreadingWindow`

A separate, non-modal top-level `QMainWindow` for text checking, opened from the tray item **Check
text…**. It shares no widgets or text with the translation window and both windows may be open at the
same time. Its layout is a splitter with its own source editor and the `ProofreadingPanel`:

- **Check** (and Ctrl+Return/Ctrl+Enter) runs checking over the editor text; the panel shows the
  issue list with the provider message, rule and replacement choices, Replace/Ignore per issue,
  Replace all with a preview, Copy corrected text, and the checking / no-issues / error states.
- Issues are highlighted in its own editor with `QTextEdit::ExtraSelection`; selecting a row selects
  the fragment. Every replacement uses one `QTextCursor` edit block, so it is one undo step; Replace
  re-checks the text, Replace all clears the stale list. Editing the text, closing the window,
  disabling checking or starting a new check cancels the stale request and clears the highlights.
- Closing hides the window and keeps its text and issues; the window knows nothing about services,
  the network or settings: it emits `checkRequested`/`checkCancelled` and receives the result from
  `AppController`.

#### `LanguageComboBox`

A `QComboBox` with internal language codes: `setLanguages(codes, includeAuto)` (sorted by
name, "Auto-detect" on top, the current language is kept if it remains in the list),
`currentCode()` / `setCurrentCode()`, signal `currentCodeChanged`. The nearest language substitution
when the service changes (§4.8) is added in old plan stage 6.

#### `SettingsDialog`

The modal dialog edits a copy of `AppSettings`; "OK" returns it, `AppController` saves and
applies the changes, "Cancel" changes nothing. Tabs:

1. **General** — autostart (with a hint if Windows disabled it in Task Manager), start
   minimized, UI language (system/English/Русский), clipboard restoration, closing the
   popup on focus loss.
2. **Hotkeys** — `QKeySequenceEdit` for Ctrl+Q, Ctrl+Shift+Q (translation with selection
   replacement), Ctrl+W, showing the translation window, checking the selection and showing the
   result in a popup (`proofreading/hotkey`), and checking and replacing the selection with the
   corrected text (`proofreading/replaceHotkey`). An empty field disables the action. Before accepting,
   single-key composition, Win32 support, and the absence of duplicates are checked. While focus is in any field,
   the dialog emits `hotkeyEditingChanged(true)`, and `AppController` suspends global
   hotkeys; after focus leaves/closes — resumes them.
3. **Translation** — source language (with "Auto-detect"), primary and additional languages, maximum
   length, auto-translate delay, and the **Fallback service** row: one optional registered service
   retried once on a retryable error (`None` means off). The additional language is used for smart
   switching when the text is already in the primary language (old plan stage 8).
4. **Services** — the groups are ordered Google, Yandex, Bing, DeepL, OpenAI-compatible, MyMemory,
   Mozhi, Reverso, DuckDuckGo, LibreTranslate. Google: mode (free/Cloud API), key (password echo).
   Yandex, Bing, MyMemory, Mozhi, Reverso and DuckDuckGo are no-key groups with their own
   unofficial-endpoint, rate-limit and block warnings; there is no common gate group or enabling
   switch. DuckDuckGo is a token-gated frontend route and says so in its hint. LibreTranslate: a
   base-URL field (empty by default; the group explains that a server must be entered) and an
   optional key with password echo for a hosted server; a self-hosted server needs no key. DeepL: mode
   (API with a key or a free web endpoint without a key), key (password echo), English variant,
   "Check key" button with an asynchronous result (`character_count`/`character_limit` or
   an error). In `free-web` mode, the key field and the check are disabled, and a warning about
   being unofficial is shown; there is no separate "DeepL (free web)" group. The check button does not block the dialog;
   the key is taken from the input field. Keys have been stored via DPAPI since old plan stage 5.
5. **Text checking** — `enabled` (the only switch and the consent for remote checking), provider
   (LanguageTool only in this version), checking language (Auto-detect plus the provider's
   languages), a self-hosted endpoint (empty means the public API), and the four categories. There is
   no key or username field, no online gate, no check-before-translation and no automatic
   replacement; the window and the hotkeys do the checking, and the second hotkey does the
   replacement.
6. **Network** — mode (no proxy/system/manual), type HTTP/SOCKS5, host, port, authentication,
   login, password (password echo), timeout, "Test connection" button with an asynchronous result.
   Fields are enabled only for manual mode; the dialog emits `proxyTestRequested()`, and
   `AppController` tests the not-yet-saved parameters via `NetworkManager::testProxy`.

#### `AppIcon`

Icons for the tray and the window. For the tray — separate variants for the light and dark taskbar theme
(`QStyleHints::colorScheme()`); during a request, an animated indicator can be shown.
The exe icon (`resources/icons/app.ico`) and the version are embedded via `resources/qtranslate.rc`.

#### Localization

Strings are marked with `tr()`/`QT_TRANSLATE_NOOP`. English is the source language; `i18n/` contains
`qtranslate_ru_RU.ts` and translations into Spanish, German, French, Portuguese (Brazil),
Italian, Polish, Ukrainian, Turkish, Chinese (Simplified), Japanese, Korean, Arabic,
and Hindi. All `.ts` files are compiled by `qt_add_translations` and embedded into `:/i18n` resources.

`core/uilanguages` stores the supported codes, native names, and the path to `.qm`. `normalize()`
resolves `system`, regional tags (`de-DE`, `ru_RU`), and special cases: `pt-PT` → `pt-BR`,
`zh-CN`/`zh-Hans` → `zh-Hans`; unsupported languages and `zh-Hant` still fall back to English.
`AppController::applyUiLanguage()` loads the required `QTranslator`, enables `Qt::RightToLeft` for Arabic,
and broadcasts `LanguageChange`; the main window reapplies static texts, the tray
rebuilds the menu, and the popup is recreated on the next call.

`tst_uilanguages` checks code normalization and the language table, `tst_translations` — the completeness of all
`.ts` files, preservation of `%1`/`%2`, emoji, and edge whitespace. Translations are a machine-assisted first
pass; before a public release, native-speaker review is desirable, especially for Arabic RTL and
long strings in settings.

Standard Qt dialogs are translated by separate `qt_<locale>.qm` files; `AppController::applyUiLanguage()`
loads them from `../translations` next to the exe (in a dev build — from
`QLibraryInfo::TranslationsPath`). `windeployqt --translations` deploys directories for
`ru,es,de,fr,pt_BR,it,pl,uk,tr,zh_CN,ja,ko,ar`; Qt 6.12 has no `qt_hi.qm`, so standard
buttons and menus for Hindi remain English.

### 4.14. Portability and the Linux support plan

Windows code is isolated: `platform/*.h` headers do not include `<windows.h>`, and the implementations are
`*_win.cpp`; the Linux backends are `*_linux.cpp`, and `*_stub.cpp` remains only for platforms
without a backend. `qtranslate_core`, `net/`, `services/`, and the UI do not use WinAPI. The Linux
tree configures, builds, and links: 53 tests (44 shared plus 9 Linux platform tests) pass under
`xvfb-run` on Debian 13 (trixie, Qt 6.8.2, GCC 14.2) and Astra Linux 1.8.7 (Qt 6.10.2, GCC 12.2;
Clang 16 is also clean), with `-Wall -Wextra` and no warnings. The project minimum stays Qt 6.5+.
X11 is the full Linux target; Wayland is limited, as the table and the notes below show.

| Module | Windows (current) | Linux X11 (0.14.0) | Linux Wayland (0.14.0, limited) |
|---|---|---|---|
| Hotkeys | `RegisterHotKey` | `XGrabKey` via xcb/Xlib | the `org.freedesktop.portal.GlobalShortcuts` portal; if unavailable — CLI commands bound in the DE |
| Selection capture | `SendInput` copy shortcut | XTest + `QClipboard` | synthetic input is unavailable; the user copies manually |
| Translation insertion | `SendInput` Ctrl+V | XTest Ctrl+V | not reliably available; the translation is put on the clipboard with a message (no synthetic input) |
| Active window | `GetForegroundWindow` | `_NET_ACTIVE_WINDOW`/`XGetInputFocus` | no reliable API; "in-field" mode is not guaranteed |
| Autostart | `Run` registry | `$XDG_CONFIG_HOME/autostart/qtranslate.desktop` | same |
| Secrets | DPAPI | libsecret | libsecret; fallback — a 0600 file + warning |
| Tray | `QSystemTrayIcon`/WinAPI | StatusNotifierItem | StatusNotifierItem; GNOME needs the AppIndicator extension |
| Settings | `%APPDATA%\qtranslate` | `$XDG_CONFIG_HOME/qtranslate` | same |
| Logs | `%LOCALAPPDATA%\qtranslate` | `$XDG_STATE_HOME/qtranslate` | same |

**CLI commands.** `--translate-popup`, `--translate-main`, `--translate-inplace` and
`--proofread-selection` are parsed by `src/app/commandline.*` and forwarded over the
`SingleInstance` socket to a running instance (or start one). They are mutually exclusive, combine
with `--minimized`/`--verbose`, and are the portable trigger for desktop shortcuts and Wayland; on
X11 they remain a convenient fallback and are covered by `tst_cli`.

**Tray.** Qt uses StatusNotifierItem/DBus. In GNOME, application icons are not shown by default, so
the AppIndicator extension is required; if the tray is unavailable, the application shows the main
window and warns instead of exiting silently. The `--translate-main` path avoids the no-tray
warning.

**Secrets.** libsecret (`secret_password_store_sync`) is used when it is found at build time and
`org.freedesktop.secrets` is available; tokens are `l:<uuid>`. Otherwise secrets are written to a
`0600` file under `$XDG_CONFIG_HOME/qtranslate/secrets` with a `0700` directory (`f:<uuid>`), and a
warning is shown in settings. A capability drop during save shows a message box; an unchanged `l:`
token is reused through a transient keyring outage, and `f:` tokens migrate to libsecret on the next
save. Silently storing passwords in plain text is not acceptable.

**Build and packages.** CMake installs `bin/qtranslate`, the freedesktop desktop file, the 256x256
hicolor icon, and `share/doc/qtranslate/LICENSE`; the top-level `debian/` makes the tree a native
source package, and
`packaging/linux/package.sh` owns the bundle and builds the trixie `tar.gz`, native `.deb`,
AppImage and `SHA256SUMS-linux.txt` in the `debian:trixie` container (KDE, GNOME, and the shell read
the `.desktop` file; `Icon=qtranslate` matches the installed icon). `--target astra` builds the
native Astra `-astra.tar.gz` and `.deb` with Astra's Qt 6.10.2; those are local verification
artifacts, not CI-published. CI publishes only trixie artifacts. The Windows platform
tests (`tst_hotkeymanager`, Windows variants of `tst_autostart`/`tst_secretprotector`) have Linux
analogues; the other 36 tests are shared.

**Wayland limitations.** Global shortcuts and synthetic input are not base capabilities of
Wayland. The `GlobalShortcuts` portal is not supported by all desktops and versions; insertion into
the active field and Ctrl+Shift+Q on Wayland cannot be guaranteed without external tools or the
RemoteDesktop portal. Therefore X11 is the full target, and Wayland is limited: the portal when
available, Ctrl+Q with manual copying, the CLI commands, in-place feedback that writes the
translation to the clipboard, and explicit warnings in the interface. No `ydotool`/`wtype` or other
synthetic-input backend is used. macOS is not planned.

### 4.15. Spelling, grammar, and punctuation checking

Implemented in roadmap stage 5 and reworked in stage 9 (2026-11-14) as a standalone feature on par
with translation, in its own window and mode. The detailed design and the deferred providers are in
[`proofreading.md`](proofreading.md). Two providers are implemented: **LanguageTool** through the
public API or a self-hosted endpoint without credentials, and **AI** through the configured
OpenAI-compatible provider (display name `AI`, id `llm`, settings on the **AI** tab; roadmap stage 12,
2026-11-16). Enabling text
checking is the only consent and there is no second online gate. The value types, `ProofreadingReply`,
`ProofreadingService`, `ProofreadingManager`, the text replacement helper, the settings group, the
**Text checking** tab, the separate `ProofreadingWindow` with its own editor, issue list and
highlighting, the external-selection popup, the `--proofread-selection` command and the two optional
hotkeys are implemented. Hunspell/Nuspell and Yandex Speller remain deferred.

- A separate `ProofreadingService` and `ProofreadingIssue` with `offset`/`length` in UTF-16,
  `message`, `replacements`, `ruleId`, `category`, `severity`.
- Providers: LanguageTool (HTTP/self-hosted, grammar and punctuation) and AI (the OpenAI-compatible
  provider, id `llm`; one request per check, edits parsed locally with a diff fallback);
  Hunspell/Nuspell (spelling only) and Yandex Speller (spelling ru/uk/en) are deferred.
- A separate "Text checking" settings tab, independent `proofreading/*` keys; API keys — DPAPI.
  `enabled` is off by default; both checking hotkeys are empty by default.
- The translation window and the checking window are separate windows and modes; the translation
  window contains no checking UI. Replacement in the checking window uses `QTextDocument` with undo.
  An external selection is checked by two hotkeys: one shows the popup with Replace selection/Copy/
  Cancel, the other replaces the selection immediately; both use the active-window check and the
  clipboard fallback shared with translate-and-replace.
- Text is not logged; public APIs have limits; for regular use, a dedicated
  LanguageTool server.

### 4.16. LLM actions and the dictionary (partially implemented)

Translation via an OpenAI-compatible provider is already implemented (§4.7.2): the `llm` service, `[llm]`
settings, and the `src/ai/openaichat.*` transport. The other actions are a future task; the full design,
providers, and criteria are in [`llm-actions.md`](llm-actions.md).

- `LlmProvider` — the same OpenAI-compatible transport for the cloud (OpenAI, OpenRouter,
  Gemini-compatible) and local servers (Ollama, LM Studio, llama.cpp).
- `AiAction`/`AiActionRegistry` — actions `translate`, `proofread`, `summarize`, `rewrite`,
  `explain`, `pronounce`; prompts with a fixed role, low temperature, and validation.
  `translate` already works as a regular `TranslationService`; the others will appear in a separate
  panel with a preview.
- The dictionary is a separate `DictionaryService`, not a `TranslationService`; sources: LLM (JSON schema),
  Google `dt=bd` for short texts, a local CSV glossary, Wiktionary. The design is in
  [`dictionary.md`](dictionary.md).
- Settings — a separate "AI" tab: base URL, model, key (DPAPI), timeout, connection test;
  `llm/*` keys. The dictionary uses the same `[llm]` settings but has its own
  cache and does not affect translation.
- The result is shown in a preview/diff; text replacement — only on confirmation.
- LLM does not replace DeepL/Google/LanguageTool by default; ASR/TTS/OCR are separate future tasks.

---

## 5. Main scenarios

### 5.1. Startup

```
main
 ├─ QApplication, setQuitOnLastWindowClosed(false)
 ├─ SingleInstance: already running? → send "activate" → exit(0)
 ├─ SettingsStore: DPAPI SecretCodec, load()   (migration, secret decryption)
 ├─ QTranslator for general/uiLanguage
 └─ AppController
     ├─ NetworkManager (timeout, applyProxy), GoogleTranslateService + DeepLService → TranslationManager
     ├─ languages/service/maxLength/restoreClipboard from settings
     ├─ MainWindow + geometry restoration; PopupWindow — lazily on the first Ctrl+Q
     ├─ TrayIcon.show()
     ├─ HotkeyManager.register(...)  → occupied combinations → log + settings hint
     ├─ Autostart::sync(settings.autostart)
     └─ if there is no --minimized and startMinimized is off → MainWindow.show()
```

Everything that is not needed for the tray icon to appear is created lazily (settings window, popup window).

### 5.2. Ctrl+Q — translation in the popup window

```
User              HotkeyMgr     AppController     SelectionGrabber   TranslationMgr   PopupWindow
    │ Ctrl+Q          │                │                  │                 │               │
    ├────────────────►│ WM_HOTKEY      │                  │                 │               │
    │                 ├─activated────► │ pos = cursor     │                 │               │
    │                 │                ├─grab()─────────► │ waiting for release │           │
    │                 │                │                  │ buffer snapshot │               │
    │                 │                │                  │ SendInput copy  │               │
    │                 │                │                  │ waiting for seq number │       │
    │                 │                │                  │ read, restore   │               │
    │                 │                │◄──cb(text)───────┤                 │               │
    │                 │                │ text empty? → showNoSelection(pos) ─────────────────► │
    │                 │                ├─showLoading(pos)────────────────────────────────────►│
    │                 │                ├─translate(req, Popup)───────────► │ cancel old     │
    │                 │                │                  │                 │ cache? → immediately │
    │                 │                │                  │                 │ service → HTTP │
    │                 │                │◄────────────── reply.finished ────┤                 │
    │                 │                ├─showResult / showError────────────────────────────► │
```

### 5.3. Ctrl+W — translation in the main window

Differs from Ctrl+Q:

- `AppController` first runs `SelectionGrabber::grab()` **without showing the window**: if shown
  and activated earlier, Ctrl+C would go to its own window instead of the program with the selection.
- After the callback, the window is shown and activated, the source text is inserted into the left field,
  the translation — into the right one. Translation starts immediately without waiting for the window to be shown:
  the window appears even before the service response.
- If there is no selection, the window simply opens with focus in the input field — this is a convenient way
  to "call the translator and type text".
- A repeated Ctrl+W during capture is ignored so as not to steal focus from the
  source program.

### 5.4. Ctrl+Shift+Q — translation with replacement of the selection

```
User           HotkeyMgr   AppController   SelectionGrabber   TranslationMgr   Windows
  │Ctrl+Shift+Q │              │                 │                │              │
  ├────────────►│ WM_HOTKEY    │                 │                │              │
  │             ├─activated──► │ target = foregroundWindow()      │              │
  │             │              ├─grab()──────────►│ buffer snapshot, Ctrl+C,     │
  │             │              │◄──text───────────┤ buffer restoration           │
  │             │              ├─translate(req, InPlace)──────────►│              │
  │             │              │◄──────────── finished ───────────┤              │
  │             │              ├─target still active? ────────────────────────────►│
  │             │              │   yes: buffer := translation, SendInput Ctrl+V,   │
  │             │              │       restore buffer after 500 ms                 │
  │             │              │   no: translation to clipboard + tray notification│
```

- The target window (`GetForegroundWindow`) is remembered **before** the capture. Our own window is not shown,
  so focus and selection remain in the input field; after the response, Ctrl+V replaces the selection.
- Translation goes through the same `TranslationManager` as Ctrl+Q, with the same smart language choice:
  with primary Russian and additional English, a Russian response is automatically translated into
  English. The `InPlace` channel does not cancel popup and main-window requests.
- If the user switched to another window while the request was in progress, the translation is **not inserted**:
  it is copied to the clipboard, and a notification is shown in the tray. This protects against insertion into
  a foreign field (including a password field).
- The clipboard is restored 500 ms after Ctrl+V. If `app/restoreClipboard` is disabled,
  the translation remains on the clipboard.
- No selection or a translation error → tray notification; the window does not appear.

### 5.5. Applying settings

```
SettingsDialog ──OK──► SettingsStore::save ──changed(old,new)──► AppController
                                                                    ├─ hotkeys changed → register/unregister only them
                                                                    ├─ autostart         → Autostart::sync
                                                                    ├─ languages/service → MainWindow/PopupWindow + TranslationManager
                                                                    ├─ maxLength         → TranslationManager + SelectionGrabber
                                                                    ├─ restoreClipboard  → SelectionGrabber
                                                                    ├─ network           → NetworkManager.applyProxy / setTimeoutMs
                                                                    ├─ popup width/focus → PopupWindow
                                                                    ├─ uiLanguage       → QTranslator + LanguageChange
                                                                    └─ service/keys     → service
```

While focus is in any `QKeySequenceEdit`, `SettingsDialog` emits
`hotkeyEditingChanged(true)`, and `AppController` suspends global hotkeys
(`HotkeyManager::setSuspended`). After focus leaves or the dialog closes, registration
is restored.

Changing the service in the tray or the main window calls `TranslationManager::setActiveService()`.
`activeServiceChanged` → `AppController::updateLanguageConfiguration()`: the language lists of both windows
are updated, an unsupported language is replaced via `Languages::closest`; the choice is saved to
`translation/service` via `SettingsStore::save()`.

### 5.6. Shutdown

"Quit" in the tray → `AppController::prepareForQuit()`: a shutdown flag (so that `closeEvent` does not hide
the window and `changed` is not applied again), saving the main window geometry to `SettingsStore`,
`HotkeyManager::unregisterAll()`, cancelling active requests, hiding the popup → `QApplication::quit()`.
A repeated call (`aboutToQuit`, session end) does nothing.

---

## 6. Error handling

| Situation | Where it is handled | What the user sees |
|---|---|---|
| Hotkey is taken | `AppController` during registration | Tray notification, warning in settings |
| No selection | `AppController` | "Nothing is selected" at the cursor / empty main window |
| No network, proxy error, TLS | service → `Network` | Error text and "Retry" in the translation window |
| Timeout | `Timeout` | "The service did not respond in N s" |
| Empty text | `TranslationManager` before the request → `EmptyText` | "Nothing to translate" |
| Invalid key | `Auth` | "Invalid DeepL API key" + "Open settings" link |
| Quota / frequent requests | `QuotaExceeded`, `RateLimited` | Explanation and advice to switch service |
| Free web endpoint blocked | service → `ServiceUnavailable` | "The translation service is unavailable", details in the log; no retry storm |
| Unexpected response format | parser → `BadResponse` | "The translation service returned an unexpected response", details in the log |
| Service not configured | `TranslationManager` before the request | "DeepL requires an API key" + "Open settings" |
| Text checking disabled | `AppController` before the selection grab | "Enable text checking in Settings → Text checking." |
| Checking provider not configured | `ProofreadingManager` before the request → `Auth` | The provider's configuration error or "The text checking provider is not configured." |
| Checking quota / frequent requests / network | `LanguageToolService` → `QuotaExceeded`/`RateLimited`/`Network`/`Timeout` | A fixed "text checking" message from `proofreadingerrortext`; the checked text is never in it |
| External selection changed or cannot be pasted | `AppController` before `sendPasteShortcut()` | The corrected text is copied to the clipboard with a fixed message; the target text is unchanged |
| Replace target is Herdr Desktop (Windows) | `AppController` before `sendPasteShortcut()` | The translation or corrected text is copied to the clipboard with a fixed message; nothing is pasted into the terminal |

C++ exceptions are not used for flow control: errors are passed in `TranslationResult`.

---

## 7. Logging, security, privacy

- `QLoggingCategory` categories: `qtranslate.app`, `.hotkey`, `.grab`, `.net`, `.translation`
  (`TranslationManager`), `.proofreading` (`ProofreadingManager`), `.service.google`, `.service.deepl`,
  `.service.languagetool`, `.service.llm-proofreading`, `.settings`, `.autostart`, `.secret`.
  Only warnings are output by default; detailed logging is enabled by the
  `QT_LOGGING_RULES` environment variable or the `--verbose` flag (writing to
  `%LOCALAPPDATA%\qtranslate\qtranslate.log` on Windows or
  `$XDG_STATE_HOME/qtranslate/qtranslate.log` on Linux, rotation at 5 MB to `.1`). The message
  handler writes the time, level, category, and text; the directory is created at startup.
- **Translated or checked texts, keys, and passwords are never written to the log** — only lengths, response codes, time.
- All requests use HTTPS only; TLS errors are not ignored.
- Secrets in the INI use DPAPI on Windows and libsecret or a `0600` fallback on Linux (§4.11).
- A single statement in both READMEs says that the text is sent to the selected provider and that a
  local server keeps it on the machine; the per-provider settings hints do not repeat it (user
  decision, 2026-11-15). The Text checking hint still explains the public versus self-hosted
  LanguageTool endpoint.

---

## 8. Testing

Unit tests (Qt Test; logic comes from `qtranslate_core`, platform modules
are linked into separate test targets):

| Test | What it checks |
|---|---|
| `tst_appinfo` | Stable application name, semantic version, and user-agent string |
| `tst_googleparser` | Parsing of gtx and Cloud API responses by fixtures: multiple sentences, language detection, empty/broken response, Cloud error codes with a body |
| `tst_googletranslateservice` | The service against a local HTTP server: free/cloud modes, body/key, splitting long text and joining, HTTP errors, connection refusal, timeout, cancellation |
| `tst_deeplparser` | Parsing `translations[]`, per-part parsing, `/v2/usage`, error codes → `TranslationError` |
| `tst_deeplservice` | DeepL against a local HTTP server: Authorization, `text` array, English variants, Developer/Growth hosts, errors, timeout, key check |
| `tst_deeplwebparser` | Parsing the DeepL web endpoint response, error codes `403/429/413/5xx`, rate limit detection in the body |
| `tst_deeplwebservice` | DeepL free web against a local HTTP server: `Authorization: None`, language codes, 5000 characters, retry on `429`, serialization and a 2 s pause, errors, timeout |
| `tst_mymemoryparser` | Parsing MyMemory fixtures: `responseData.translatedText`, numeric/string `responseStatus`, optional `detectedLanguage`, quota/HTTP/HTML and malformed bodies; fixed error messages without the response details |
| `tst_mymemoryservice` | MyMemory against a local HTTP server: the `GET` query and `mt=1`, language codes, rejected `auto`, 500-byte UTF-8 chunks and edge whitespace, 350 ms chunk pacing, serialized requests, cancellation, HTTP/HTML/quota/timeout errors, messages without the text or URL |
| `tst_mozhiparser` | Parsing Mozhi fixtures: `translated-text`, `detected`, `source_language`, `target_transliteration`, `auto`, HTML/JSON/plain-text errors, the HTTP status mapping and fixed messages without the body or URL |
| `tst_mozhiwebservice` | Mozhi against a local HTTP server: the `GET /api/translate` query, an instance path prefix, `engine`/`from`/`to`/`text`, Google-style codes, `auto`, 5000-unit chunks, 500 ms pacing, serialization, cancellation, HTTP/HTML/JSON/timeout errors, a refused cross-origin redirect, `applySettings()` and the non-abort behaviour |
| `tst_yandexwebparser` | Parsing Yandex fixtures: the array response with `text`/`from`, extra fields and a second element ignored, `from` mapping, empty/non-object/malformed bodies, HTML/captcha, JSON and plain-text rate-limit/block bodies, the status mapping and fixed messages without the text, body or URL |
| `tst_yandexwebservice` | Yandex web against a local HTTP server: the POST form, content type, all fields, UTF-8 percent-encoding, the browser User-Agent on this request only, mapped target codes, constant `targetLang=auto`, `auto` source, 5000-unit chunks, the 750 ms default pause, serialization, cancellation, a refused cross-origin redirect, HTTP/HTML/JSON/rate-limit/timeout errors and messages without the text or URL |
| `tst_bingwebparser` | Parsing Bing fixtures: the token-page markers (`IG`, the first `data-iid`, the abuse-prevention key/token/lifetime, the optional `muid`/`sid`/`tid`), `MUID` from `Set-Cookie` values (exact name; `MUIDB` is not matched), the `detectedLanguage`/`translations[].text` response, provider/HTML/plain-text errors and fixed messages without the page, text or URL |
| `tst_bingwebservice` | Bing web against a local HTTP server: the two-step GET/POST, browser User-Agent, manual cookie attributes and the explicit `MUID`, the urlencoded fields/order/UTF-8 encoding, mapped target codes and `auto-detect`, 5000-unit chunks, 1000 ms pacing, the token+MUID cache, the one-time 401 refresh/retry, 403 as a block, serialization/cancellation, a refused cross-origin redirect, cookie isolation and message/log hygiene |
| `tst_reversoparser` | Parsing Reverso fixtures: the flat success object with `translation`/`directionFrom`/`directionTo`, `success: true`/`error: false`, the error flag and `success: false` under HTTP 200, the validated short `message` versus the fixed literals, malformed/non-object/empty bodies, HTML/rate-limit/block plain text and the status mapping without the text, body or URL |
| `tst_reversoservice` | Reverso against a local HTTP server: the seven-field JSON `POST`, browser User-Agent on this request only, manual cookie attributes and cookie isolation, UTF-8 text, all 36 directions, `auto`/unmapped/empty rejection with zero requests, 5000-unit chunks with edge whitespace, 600 ms default and 100 ms pacing, serialization/cancellation, a failed middle chunk, classified errors, the provider message, timeout, closed server, a refused cross-origin redirect and message/log hygiene |
| `tst_duckduckgoparser` | Parsing DuckDuckGo fixtures: the `vqd="..."` token (the unquoted form ignored, an empty or truncated token rejected), `detected_language`/`translated`, `invalid_text`/`invalid_to`, HTML and plain-text errors, the status mapping and fixed messages without the text, body or URL |
| `tst_duckduckgoservice` | DuckDuckGo against a local HTTP server: the token GET with a browser User-Agent, the POST to `translation.js` with the raw chunk body and the `vqd`/`query`/`to`/`from` order, `auto` without `from`, the token cache and its one-time `403` refresh, 900-unit chunks, 1000 ms pacing, serialization/cancellation, a refused cross-origin redirect, cookie isolation and hygiene of messages and logs |
| `tst_libretranslateparser` | Parsing LibreTranslate fixtures: `translatedText` and `detectedLanguage.language`/`confidence`, the JSON `error` body with several statuses, key/permission text as `Auth`, `invalid_text`/`invalid_to`, HTML and malformed bodies, the status mapping and fixed messages without the text, body, URL or key |
| `tst_libretranslateservice` | LibreTranslate against a local HTTP server: the JSON `POST` with `q`/`source`/`target` and `api_key` only when set, `Accept-Language: en`, a base URL with a path prefix, `auto` and detected language, the 51-code table and rejected pairs, 5000-unit chunks and 500 ms pacing, serialization/cancellation, a refused cross-origin redirect, `Auth`/`RateLimited`/`TooLong`/`Network`/`BadResponse`, `configurationError()` for an empty URL, `applySettings()` and message/log hygiene |
| `tst_queuedwebservice` | The shared per-host queue on a fake service: one reply at a time, the rate pause, aborting a queued reply, deleting the active reply, `noteRequestSent()` restarting the pause, a multi-chunk reply holding its slot |
| `tst_openaichat` | Chat Completions request serialization (model, messages, temperature, `max_tokens`, stream), response parsing, error and finish-reason mapping, model list, endpoint building |
| `tst_openaicompatibleservice` | The OpenAI-compatible service against a local HTTP server: configuration errors, chat request, source language, plain-text and fenced-JSON responses, whitespace, HTTP errors, timeout, cancellation, OpenRouter key rules, model loading and edited base URL |
| `tst_languages` | Code mapping in both directions, `EN-US/EN-GB` variants, `PT-BR`, `deepl-web`, MyMemory codes (`zh-CN`, `zh-TW`, `no`, `tl`), Mozhi codes (`zh-CN`, `zh-TW`, `iw`, `jw`, `no`, `tl`, `pt`), Yandex codes (`zh`, `no`, `pt`, `he`; `zh` reverses to `zh-Hans`), Bing codes (`pt`, `pt-PT`, `sr-Cyrl`, `nb`, `sr-Latn`→`sr`), Reverso's six codes (`en`, `fr`, `de`, `es`, `it`, `ru`; `auto` and every other code empty), LanguageTool's 30 `longCode` pairs (`en-US`, `ru-RU`, `zh-CN`, `tl-PH`; `auto` not in the explicit list; `zh-Hant`/`hi`/`ko`/`tr`/`vi` empty), `closest` when the service changes, unknown codes |
| `tst_networkmanager` | Proxy types, HTTP proxy with authentication and `CONNECT`, SOCKS5 with login/password, `testProxy`, clear errors and no password in the text |
| `tst_popupplacement` | Positioning of the Ctrl+Q window: reflection at edges, pressing against the screen, a second monitor with negative coordinates |
| `tst_popupwindow` | Popup states (offscreen): request, result, copying, error/"Retry", language change, pinning, automatic hint closing |
| `tst_proofreadingmanager` | Registry, `Window`/`InPlace` channels, cancellation, every pre-network refusal with zero provider calls, asynchronous `finished()`, caller-owned replies, log hygiene |
| `tst_languagetoolparser` | The `matches[]` parser: category mapping, UTF-16 offsets with an emoji, ordered replacements, invalid ranges, HTML/malformed/empty bodies and the status table, fixed messages without the body |
| `tst_languagetoolservice` | The service against a local HTTP server: endpoint fallback, the request form without credentials, `auto`, chunking with offset shifts and de-duplication, the category filter, the error matrix, timeout, abort, cookie isolation, log hygiene |
| `tst_llmproofreadingparser` | The prompt (field names, data-not-instructions, language, category narrowing), the edits path (exact UTF-16 offsets, fenced/prose-wrapped/bare-array answers, emoji before an error and as `original`, a repeated fragment, an absent fragment, deletions, adjacent and overlapping edits), the category filter, the classification matrix, and `ProofreadingText::corrected()` as the invariant over every diff fixture (47 cases) |
| `tst_llmproofreadingservice` | The service against a local HTTP server: request shape and headers, shifted offsets with the corrected-text invariant, the three clean-answer forms, the plain-text fallback, a partial answer, `finish_reason: "length"` and `413`, malformed answers, nine HTTP statuses, an `error` object in `200`, an unsupported language and empty text without a request, timeout, abort, log hygiene (27 cases) |
| `tst_mainwindow` | Translation window (offscreen): no checking widget or button, translate, auto-translate and copy paths |
| `tst_proofreadingwindow` | Separate checking window (offscreen): issues, highlighting, Replace/Ignore/Replace all with preview, undo, copy, states, disable clears and cancels, stale cancellation |
| `tst_proofreadingpopup` | External-selection popup (offscreen): non-activating flags, corrected preview, Replace selection/Copy/Cancel, the error message and the `Cancelled` path |
| `tst_proofreading_selection_x11` | Linux: real `SelectionGrabber`, popup and `sendPasteShortcut()` against a focused editor; clipboard restore and the no-focus premise (6 cases) |
| `tst_textchunker` | Splitting by paragraphs/sentences, words longer than the limit, surrogate pairs are not split; `splitUtf8` splits by UTF-8 bytes without breaking a multi-byte sequence; `splitWithOffsets` preserves exact UTF-16 offsets |
| `tst_hotkeysequence` | `QKeySequence` ↔ `(MOD, VK)`, unsupported keys |
| `tst_hotkeywarnings` | Unavailable shortcuts: record/forget per action, clearing, ascending order, empty and duplicate texts dropped (10 cases) |
| `tst_hotkeymanager` | `RegisterHotKey`: shortcut conflicts, `setSuspended`, delayed registration (Windows; built together with `platform/hotkeymanager_win.cpp`) |
| `tst_hotkeymanager_x11` | X11 `XGrabKey`: registration, Lock/NumLock variants, auto-repeat, suspend/resume, Wayland refusal (16 cases) |
| `tst_hotkeymanager_wayland` | `GlobalShortcuts` portal against a mock DBus: session, batched bind, asynchronous failures, `Activated`/`Deactivated`, suspend, close (20 cases) |
| `tst_hotkey_selection_x11` | Real X11 manager + grabber + focused editor: release-order cases and the >300 ms hold (7 cases) |
| `tst_selectiongrabber_linux` | X11 selection capture, clipboard restore, Wayland clipboard read, timeouts (12 cases) |
| `tst_windowactivation_linux` | `_NET_ACTIVE_WINDOW`/`XGetInputFocus`, `_NET_WM_STATE_FULLSCREEN`, `_NET_WM_PID`, XTest paste, Wayland 0/false (13 cases) |
| `tst_cli` | CLI parser, mutual exclusion (including `--proofread-selection`), two-process forwarding, the `proofread-selection` wire line and the legacy wire lines (30 cases, Linux) |
| `tst_settings` | Default values, writing/reading, version migration, portable path, DPAPI-compatible secret encryption, the `[mozhi]` defaults, the fallback id normalization and order, the legacy free-services key being ignored, the `[proofreading]` defaults/normalization/endpoint/categories, and canonical round trip |
| `tst_settingsdialog` | Filling tabs (including keys/mode/variant), returning the changed copy, checking shortcuts and languages, suspending global hotkeys, key check request, the provider group order, the MyMemory/Mozhi/Yandex/Bing/Reverso groups being always enabled, the `Fallback service:` row on the Translation page, the **Text checking** tab without an online gate, endpoint validation, the two proofreading hotkeys, and the unavailable-shortcut hint being shown and hidden (offscreen) |
| `tst_secretprotector` | Windows: DPAPI round-trip, empty and corrupted data. Linux: libsecret token round-trip, `0600` fallback, capability probe, migration (7+1 in trixie, 8/8 on Astra) |
| `tst_autostart` | Windows: `Run` command format. Linux: desktop entry quoting, `--minimized`, repair, removal (6 cases) |
| `tst_translationmanager` | Cancelling requests in a channel, cache, retry to the additional language, the one-hop fallback policy (triggers, non-triggers, pre-request `Auth`, any registered service, no second hop, cache) — on a fake service; any registered service can be active |
| `tst_uilanguages` | Supported UI languages, normalization of `system`/regional tags, `.qm` resources |
| `tst_translations` | Completeness of all `.ts` files, preservation of `%1`/`%2`, emoji and edge whitespace |

Services are tested by substituting the network: a fake `TranslationService` for the manager and a
local HTTP server (`QTcpServer`) with predefined responses to check error codes,
timeouts, and proxies.

Windows manual checklist before release: selection capture in Notepad, a browser, Word, VS Code,
Telegram; a window in an administrator process (expected not to work); the clipboard after
translation matches the source; Ctrl+Q at screen edges and on two monitors with different scaling;
Ctrl+Shift+Q in an input field (selection replacement, clipboard restoration, protection when the
window changes); operation through HTTP and SOCKS5 proxies with authentication; autostart after a
reboot.

Linux manual checklist before release: on a real X11 session, Ctrl+Q/Ctrl+Shift+Q/Ctrl+W, the tray
menu, settings persistence, autostart create/remove, the four CLI commands with and without a
running instance, single-instance forwarding, clipboard restoration, the **Text checking** tab and
its separate checking window with the tray item, and the two external-selection actions with an
assigned `proofreading/hotkey`/`proofreading/replaceHotkey` (the click on a non-activating popup
under a real window manager is a manual gap); under a headless
Weston, the missing-portal warning, no X11 connection and no synthetic input; on a portal-capable
desktop, the `GlobalShortcuts` happy path (otherwise not performed). The Astra `.deb` install/remove
and the trusted-client step are checked on Astra; the trixie artifacts are checked on trixie and
their failure on Astra is recorded, never claimed as working.

### 8.1. Final verification results (old plan stage 8)

Checked manually on Release (Windows 11, one 3840×2160 monitor, 175% scaling):

- the UI language switches English ↔ Русский in settings without restart: the main window,
  the tray and its menu update immediately, the choice is saved in the INI;
- smart language on real Google: Russian text with the target "Russian" is automatically translated into
  English (two requests `ru → ru` and `ru → en` in the log), status "Detected language: Russian";
- cache: re-translating the same text takes ~3 ms, `Cache hit` in the log, no new network requests;
  errors are not cached (three 429 responses in a row did not create entries);
- DPI: `GetProcessDpiAwareness` = 2 (per-monitor), the window context is compared with
  `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`; the exe icon and the window `WM_GETICON` match
  `resources/icons/app.ico`;
- system mode and manual HTTP proxy (real proxy `127.0.0.1:2080`): translation works;
- Ctrl+Q in Notepad and Edge: the window shows the translation, the clipboard is restored;
  Ctrl+W moves the source and translation to the main window, the clipboard is also restored;
- Ctrl+Shift+Q in the Edge textarea: the selected Russian text was replaced with the English translation, the clipboard
  was restored; when switching to another window during the request, insertion did not happen,
  the translation remained on the clipboard and a notification was shown;
- Ctrl+Q at the bottom-right edge of the screen remains within the work area.

Environment limitations: Word and VS Code are not installed; Telegram is installed and authorized, but selection
in private chats was not tested; there is no second monitor with different scaling; a clean Windows without Qt is
unavailable (starting `build/dist/bin/qtranslate.exe` without Qt in `PATH` was tested); a real reboot
for autostart and a proxy with authentication were not tested; see §9.2.

### 8.2. CI and release verification 0.9.1

v0.9.0 — the first public release candidate; v0.9.1 — a patch with installer checkboxes and
updated documentation.

Local verification (Windows 11, Qt 6.12.0 MSVC 2022 x64):

- Debug and Release: build without `/W4` warnings, **17/17 tests**;
- `package.ps1` built `qtranslate-0.9.1-win64.zip` (22.4 MB),
  `qtranslate-0.9.1-win64-setup.exe` (16.6 MB) and `SHA256SUMS.txt`; both checksums
  matched the files;
- installer: silent installation into a separate directory, exe `FileVersion` = 0.9.1 (`qtranslate
  --version` → `qtranslate 0.9.1`), a Start menu shortcut was created; starting `bin\qtranslate.exe`
  without Qt in `PATH` succeeded, `Qt6Core.dll` and `vcruntime140.dll` loaded from the installation directory;
- `AppMutex`: with qtranslate running, the uninstaller exited with code 1 and did not delete files;
- installer tasks: by default the Start menu and autostart are enabled, the desktop is disabled;
  installation with `/TASKS=desktopicon` disables the menu and autostart; upgrading with
  `autostart=false` does not re-enable it; on uninstall the `Run` entry is removed;
- uninstall: exe and shortcut removed, the installation directory cleaned, `%APPDATA%\qtranslate\qtranslate.ini`
  preserved;
- portable zip: unpacked into a separate directory, `bin\qtranslate.exe` started without Qt in
  `PATH`, Qt and CRT loaded from the archive.

CI artifacts (Qt 6.8.3 LTS, `windows-latest`) were downloaded and checked separately: zip 22.5 MB,
installer 16.4 MB; installation, starting without Qt in `PATH`, uninstall, and checksums — all in order.
CI: the workflow `.github/workflows/build.yml` builds and tests Release on `windows-latest`,
then repeats packaging; on the `v0.9.1` tag it publishes the release.

- workflow: https://github.com/youkaicat/QTranslate/actions/workflows/build.yml
- successful tag run: https://github.com/youkaicat/QTranslate/actions/runs/41908976474
- release: https://github.com/youkaicat/QTranslate/releases/tag/v0.9.1

Files downloaded from the release matched `SHA256SUMS.txt`.

### 8.3. CI and release verification 0.10.0

Local verification (Windows 11, Qt 6.12.0 MSVC 2022 x64):

- Debug and Release: build without `/W4` warnings, **21/21 tests**;
- `package.ps1` built `qtranslate-0.10.0-win64-setup.exe` (11.51 MB),
  `qtranslate-0.10.0-win64.zip` (14.58 MB) and `SHA256SUMS.txt`; checksums verified;
- `build/dist` — 35.0 MB; the ZIP has 41 entries, 13 Qt translations, `opengl32sw.dll` is absent;
- installer: silent installation into a temporary directory, `FileVersion`/`ProductVersion` = 0.10.0,
  starting `bin\qtranslate.exe` without Qt in `PATH`, uninstall; `%APPDATA%\qtranslate\qtranslate.ini`
  and `HKCU\...\Run` restored after the check;
- live smoke test of DeepL free web through the built service: `Hello, world` → `Hallo, Welt`,
  `detected_source_language=en`;
- CI (Qt 6.8.3 LTS): setup 10.63 MB, ZIP 13.12 MB; hashes matched `SHA256SUMS.txt`;
  the CI installer was checked by silent installation, launch, and uninstall;
- CI tag run: https://github.com/youkaicat/QTranslate/actions/runs/41930568365
- release: https://github.com/youkaicat/QTranslate/releases/tag/v0.10.0
- old tags `v0.9.0`/`v0.9.1` are not changed.

### 8.4. CI and release verification 0.11.0

Local verification (Windows 11, Qt 6.12.0 MSVC 2022 x64):

- Debug and Release: build without `/W4` warnings, **23/23 tests**;
- `package.ps1` built `qtranslate-0.11.0-win64-setup.exe` (12 097 066 bytes),
  `qtranslate-0.11.0-win64.zip` (15 333 372 bytes) and `SHA256SUMS.txt`;
- `build/dist` — 36 845 376 bytes; the ZIP has 41 entries, 13 Qt translations;
- installer: silent installation into a temporary directory, `ProductName=QTranslate`,
  `FileVersion`/`ProductVersion` = 0.11.0, starting without Qt in `PATH`, uninstall; the Run entry
  of autostart is created and removed, `%APPDATA%\qtranslate\qtranslate.ini` and `HKCU\...\Run`
  restored after the check;
- live smoke test of OpenRouter through SOCKS5 `127.0.0.1:2080`: `Hello, world` → `Привет, мир`,
  `openrouter/free`, HTTP 200;
- the OpenAI-compatible provider works with a configurable base URL, key, and model; DeepL free web
  is merged into the `free-web` mode of a single DeepL service;
- CI (Qt 6.8.3 LTS): setup 11 173 822 bytes (10.66 MB), ZIP 13 795 207 bytes (13.16 MB);
  hashes matched `SHA256SUMS.txt`; the CI installer was checked by silent installation, launch without Qt in
  `PATH`, and uninstall; `ProductName=QTranslate`, `ProductVersion=0.11.0`;
- CI tag run: https://github.com/youkaicat/QTranslate/actions/runs/41943741295
- CI `main` run: https://github.com/youkaicat/QTranslate/actions/runs/41943729918
- release: https://github.com/youkaicat/QTranslate/releases/tag/v0.11.0

---

## 9. Accepted decisions and development

### 9.1. Accepted decisions

| Question | Decision |
|---|---|
| Ctrl+Q / Ctrl+W are captured from all programs | Keep as default, without warnings; they can be changed in settings (§4.3) |
| Ctrl+Alt on a non-English layout | Qt may return `GroupSwitchModifier` (AltGr); normalize it to `MOD_CONTROL \| MOD_ALT`, otherwise the combination would be rejected incorrectly (§4.3) |
| HTTPS proxy | HTTP proxy with a `CONNECT` tunnel; TLS to the proxy is not supported (§4.10) |
| Windows of processes launched as administrator | Selection capture does not work in them — this is a known limitation, we do not work around it (§4.4) |
| Pinning 📌 in the popup window | Active until the window is closed; a new Ctrl+Q starts in an unpinned state (§4.13) |
| HTTP/2 and free Google | Force HTTP/1.1: gtx consistently returned `429` for Qt HTTP/2 requests, works over HTTP/1.1 (§4.10) |
| Translation with replacement of the selection | A separate Ctrl+Shift+Q action; does not change Ctrl+Q. Insert only if the original window is still active; otherwise the translation is copied to the clipboard and a notification is shown (§5.4) |
| Installer | Inno Setup 6.3+/7, **per-user** installation without UAC to `%LOCALAPPDATA%\Programs\qtranslate`; Start menu (on), desktop (off), and autostart (on) tasks; autostart is synchronized with the application setting; settings are preserved on uninstall (§3.4) |
| Portable build | Remains the second release artifact: a ZIP with `bin/`, `plugins/`, `translations/`; needed by users without installation rights (§3.4) |
| CI and releases | GitHub Actions with a Windows job on `windows-latest` and a Linux job in `debian:trixie`; push/PR build and test, the `v*` tag publishes the installer, ZIP, `SHA256SUMS.txt`, the Linux tar.gz/`.deb`/AppImage, and `SHA256SUMS-linux.txt`; the tag version is checked against CMake in the Windows job (§3.4) |
| Checksums | `SHA256SUMS.txt` remains a separate release asset but is not listed in README/Downloads; if needed, the user can find the file |
| Linux | Linux x86_64 is supported from 0.12.0: X11 is a full target, Wayland is a portal/CLI fallback with explicit limitations; trixie artifacts are CI-built and Astra needs a native build; macOS is not planned (§4.14) |
| Text checking providers | The first version ships **LanguageTool only**, through the public API or a self-hosted endpoint and **without credentials**. Premium `username`/`apiKey` support is deferred; Hunspell/Nuspell, Yandex Speller and the LLM checker are not part of stage 5 (§4.15) |
| Checking privacy | `proofreading/enabled` is the only consent; it covers every remote endpoint including self-hosted LanguageTool and the OpenAI-compatible provider used for checking (which shares `[llm]` with translation), and there is no second online gate. Text checking does not reuse the translation services' protocol objects or `proofreading/*` default keys (§4.11, §4.15) |
| External checking replacement | The popup hotkey offers whole-selection replacement after confirmation; the second hotkey replaces the selection immediately. A changed foreground window or no target copies the corrected text to the clipboard; undo depends on the other application (§4.15, `proofreading.md`) |
| Checking defaults | `enabled` is off and both checking hotkeys are empty, so no combination is taken silently and nothing is sent until the user enables checking (§4.11, §4.3) |
| Win+V history entry during capture | The intermediate Ctrl+C may leave an entry; exclusion formats protect only clipboard restoration. A full workaround is a UI Automation strategy (§4.4, §9.2), accepted as future development |

### 9.2. Limitations and possible development

Limitations of the environment in which the final verification was performed (not application defects):

- Word and VS Code are not installed — selection capture in them was not tested; Telegram is authorized, but
  private chats were not opened.
- There is no second monitor with different scaling; one 3840×2160 monitor at 175% was tested.
- A clean Windows without Qt is unavailable; starting the self-contained `build/dist` without Qt in `PATH` was tested.
- A real Windows reboot for autostart and an external proxy with authentication were not tested
  (local HTTP/SOCKS5 proxies with authentication are covered by `tst_networkmanager`).
- Capture in windows of administrator processes and the Win+V entry are known limitations (§9.1).
- The installer is not code-signed: Windows SmartScreen may show a warning. There is no certificate
  in the project; options and requirements are described in [`code-signing.md`](code-signing.md).
  Adding a signature does not change the artifact format.
- Linux is implemented from 0.12.0 (39 tests at the 0.12.0 release; 50 now, X11 full, Wayland
  limited); the 0.11.x releases remain Windows-only, so the Linux packages appear only with 0.12.0.
  The trixie artifacts do not run on Astra 1.8.7, which needs the separate native build (§4.14).
  macOS is not planned.
- Reverso is a niche fallback: it supports only `en`, `fr`, `de`, `es`, `it` and `ru` and cannot
  detect the source language, so `auto` is rejected with a message asking for an explicit source.
  Its 600 ms pause and 5000 UTF-16-code-unit chunk are conservative assumptions, not measured
  limits. A live `cps.reverso.net` smoke may be blocked or not performed.

Possible development:

1. **Capture via UI Automation** without using the clipboard (§4.4): the "UIA →
   clipboard" chain, TextPattern/GetSelection, a fallback for programs without UIA.
2. **Dictionary entries** — a separate service/panel, not part of translation: LLM via a JSON schema,
   Google gtx `dt=bd` for short texts, a local CSV glossary, and Wiktionary. Show
   parts of speech, meanings, examples, synonyms, and transcription for individual words and short phrases.
   Design — [`dictionary.md`](dictionary.md); the Google format is undocumented.
3. Additional official services (Microsoft Translator, Amazon Translate, Yandex,
   PROMT, LibreTranslate) — a new `TranslationService` class.
4. Text-to-speech (`QTextToSpeech`), translation history.
5. **Linux** — implemented for 0.12.0: X11 `platform/*`, Wayland via the `GlobalShortcuts` portal
   and a CLI fallback, `.deb`/AppImage/Astra packages (§4.14); remaining work is the real
   portal-capable Wayland check and a broader desktop matrix.
6. **Localization into major world languages** — old plan stage 12 is done: Spanish, German, French,
   Portuguese (Brazil), Italian, Polish, Ukrainian, Turkish, Chinese
   (Simplified), Japanese, Korean, Arabic, Hindi; RTL and translation checks in CI (§4.13).
   Translations require selective native-speaker review before a public release.
7. **Code signing** of the installer ([`code-signing.md`](code-signing.md)) and auto-update over
   the installed version.
8. **Free web endpoints** — DeepL web is implemented as the `free-web` mode of a single "DeepL"
   service without a key (§4.7.1); MyMemory (§4.7.3), Mozhi (§4.7.4), Yandex web (§4.7.5), Bing web
   (§4.7.6) and Reverso (§4.7.7) are implemented as ordinary no-key providers. Rate limits and an
   unofficial-status warning apply to all. The opt-in gate that once guarded them was removed on
   2026-11-14: every service is available by default and there is no enabling switch. Details and
   priorities — [`free-endpoints.md`](free-endpoints.md).
9. **Local offline translation** — Argos models + CTranslate2 without Python: model download by
   button, pivot through English, fallback to the cloud. Details and PoC — [`local-translation.md`](local-translation.md).
10. **Spelling, grammar, and punctuation checking** — implemented in stage 5, reworked in stage 9 and
    given a second provider in stage 12: LanguageTool (public API or self-hosted, no credentials) and
    the OpenAI-compatible provider (**AI**, id `llm`) share the issue list, the preview and the
    replacement flow;
    `proofreading/enabled` is the only consent. A separate **Text checking** tab and a separate
    non-modal checking window, and two external-selection hotkeys: popup result and check-and-replace.
    Deferred: Hunspell/Nuspell and Yandex Speller, the premium LanguageTool credentials, and chunking
    for AI checks longer than the model context. Known gaps:
    a click on the non-activating popup under a real window manager is unverified; the grabber waits
    a fixed 400 ms for the clipboard; the `QSKIP` for a missing `DISPLAY` is unreachable because
    `QTEST_MAIN` creates the xcb application first; a paste-shortcut failure reuses the shared
    "translation" wording; disabling checking while a selection grab is already running can still
    send one request. Details — [`proofreading.md`](proofreading.md), §4.15.
11. **LLM actions** — translation already works via an OpenAI-compatible provider (OpenRouter by
    default, cloud or local); checking, summarization, rewriting, explanation, and pronunciation
    are planned. The dictionary is a separate `DictionaryService` ([`dictionary.md`](dictionary.md)).
    Details — [`llm-actions.md`](llm-actions.md), §4.16.

---

## 10. Implementation order

The step-by-step plan by stages is in the active roadmap [`roadmap/qtranslate/plan.md`](roadmap/qtranslate/plan.md); the detailed history of the old flat plan was moved to [`roadmap/qtranslate/legacy-plan.md`](roadmap/qtranslate/legacy-plan.md) in stage 1 of the migration.

---

## 11. Documentation and roadmap

### 11.1. Context

Before the migration, the project documentation was Russian and authoritative: `doc/architecture.md`, `doc/plan.md`, `doc/handoff.md`, and the design notes in `doc/`. `README.md` is English, `README.ru.md` is Russian, and the release notes in `doc/releases/` are already English. The flat plan, archived as `doc/roadmap/qtranslate/legacy-plan.md`, contains the detailed history of stages 1-12, the partial work on stages 13 and 16, and the remaining stages 11 and 13-17. This is a personal project with no Jira issue numbers; commit messages follow the repository's existing style without a Jira key.

The lead agent works with a tree roadmap rather than a flat plan. The existing documents did not provide that structure, so the project needed a one-time documentation migration and an English baseline, which the migration in stage 1 provided.

### 11.2. Decision

Adopt a tree roadmap under `doc/roadmap/`, keep one active map for the project, and move the active documentation to English. Preserve the old flat plan as a Russian historical archive next to the new map. Do not change product code during the migration, with one approved exception: the stale `doc/plan.md` reference in the comment at `src/platform/selectiongrabber_win.cpp:248` is repointed to the archive, and nothing else in the code changes.

The active map is `doc/roadmap/qtranslate/plan.md`. Stage 1 archived the old plan as `doc/roadmap/qtranslate/legacy-plan.md`. The map list is `doc/roadmap/README.md`. The migration is the first stage of the new map; the remaining product work follows the old plan order: Linux, free web endpoints, local offline translation, proofreading, LLM actions, and the dictionary.

### 11.3. Repository layout

```
doc/
  architecture.md
  handoff.md
  code-signing.md
  dictionary.md
  free-endpoints.md
  llm-actions.md
  local-translation.md
  proofreading.md
  releases/
    ...
  roadmap/
    README.md
    qtranslate/
      plan.md
      legacy-plan.md
      journal.md
      01-documentation-migration/
        plan.md
        ...
      02-linux/
        plan.md
      ...
```

- `doc/roadmap/README.md` lists maps by slug, status, one-line description, and link.
- `doc/roadmap/qtranslate/plan.md` is the root node (`kind: root`) and the active roadmap.
- `doc/roadmap/qtranslate/legacy-plan.md` is the Russian original of the old flat plan. It is a file next to the root plan, not a roadmap node. It is kept for history and rationale.
- `doc/roadmap/qtranslate/journal.md` is created and maintained by the lead. It records "Where we left off" and decisions. It is not a roadmap node.
- Stage directories (`NN-slug/plan.md`, `kind: stage`) and task directories (`NN-slug/plan.md`, `kind: task`) are created by the lead and its planner. The architect does not create them.
- A roadmap node is a directory containing `plan.md`. Other files and directories in the map are not nodes.

### 11.4. Language policy

- Active project documentation is English: `doc/architecture.md`, `doc/handoff.md`, the design notes in `doc/`, `i18n/README.md`, `AGENTS.md`, and the roadmap.
- `README.md` stays English and `README.ru.md` stays Russian as the user-facing localisation. Keep them in sync.
- Code comments are not translated in this migration. Translating them is a separate task and would create unrelated code churn.
- The archived `legacy-plan.md` stays Russian. It is not active documentation and is clearly marked as historical.
- Release notes in `doc/releases/` are already English; keep them English.
- English text may quote a Russian UI string where the distinction matters. Prefer the English source string; keep the quoted Russian only when the Russian UI label itself is the subject.
- The roadmap root uses `lang: en`. Headings and field names in the map are English.

### 11.5. Roadmap format

The lead's tree rules define the generic workflow. The project records the map location, language, and stage order in this document and in `AGENTS.md`.

Root node:

```yaml
---
kind: root
status: todo
lang: en
source: doc/architecture.md
---
```

The root body contains the title, goal, `## Done when`, a short `## History`, and `## Stages`. The history summarises completed work and links to the detailed Russian archive. The stages list the remaining work in order. Stage directories are created when the lead starts each stage.

Stage node:

```yaml
---
kind: stage
status: todo
---
```

The stage body contains the title, goal, what to do and what is touched, `## Done when`, depends on, and risks plus what is needed from the user. The lead's planner splits the stage into tasks when the stage starts.

Task node:

```yaml
---
kind: task
status: todo
detailed: true
---
```

The task body contains `## Task`, `## Steps`, `## Done when`, and, after completion, `## Outcome`. The coordinator fills the outcome after the commit.

Statuses are `todo`, `in-progress`, `done`, `blocked`, and `dropped`. A blocked or dropped node states the reason in its body. `jira` is absent because this project has no Jira key. The lead asks the user about the branch and the commit/push policy when the roadmap starts; the project rules in `AGENTS.md` govern pushing.

### 11.6. Migration

The migration is stage 1 of the roadmap. The lead performs these steps:

1. Create the stage directory and tasks; the roadmap README and root plan already exist.
2. Move `doc/plan.md` to `doc/roadmap/qtranslate/legacy-plan.md`. Add an English header that marks the file as a historical Russian archive and points to the active `plan.md`. Update its relative links to `../../...` so they still resolve.
3. Translate `doc/architecture.md` sections 1-10 to English, keep section 11, and translate the title and headings. Section 10 already points to the new roadmap.
4. Translate `doc/handoff.md` to English. Update the release process to reference the roadmap and the legacy plan instead of the old flat plan. Record the manual checks that were never completed as known gaps.
5. Translate the design notes: `doc/code-signing.md`, `doc/dictionary.md`, `doc/free-endpoints.md`, `doc/llm-actions.md`, `doc/local-translation.md`, `doc/proofreading.md`, and `i18n/README.md`.
6. Update design-note stage references to the new roadmap numbering. Keep the old plan stage numbers in parentheses where they help trace history.
7. Update `AGENTS.md`: English design docs, roadmap location, archive location, release process, and the absence of a Jira key.
8. Search for `doc/plan.md` references. Update active documents to the roadmap or the archive; keep historical references only in the archive and release history.
9. Update `README.md` or `README.ru.md` only if a link actually changed. Keep the READMEs in sync.
10. Verify links, English prose, roadmap frontmatter, and that no code changed except the one approved
    comment line in `src/platform/selectiongrabber_win.cpp`.

### 11.7. References and compatibility

- The old plan's links to `architecture.md`, `free-endpoints.md`, `local-translation.md`, `proofreading.md`, `llm-actions.md`, and `dictionary.md` become `../../...` after the move. The archive header explains the change.
- Design notes that cite "stage 13", "stage 14", and so on now cite the new roadmap stage and keep the old number in parentheses. The old plan remains the detailed history.
- Release notes are English and do not need translation. Update them only if they link to the old plan.
- Code comments and source files are not touched, except the one approved comment line in
  `src/platform/selectiongrabber_win.cpp` that now points to the archive. Any other documentation
  change that would require a code comment change is deferred to a separate task.
- The migration is documentation-only except the one approved comment line in `src/platform/selectiongrabber_win.cpp`, which needs no build; any other code or test change requires the relevant Debug and Release checks and all 28 tests.

### 11.8. Verification

- Run the lead's tree overview command and confirm the root plan has valid `kind`, `status`, and `lang`.
- Check every relative Markdown link in `doc/` resolves to an existing file.
- Search for Cyrillic in active documentation, excluding `README.ru.md`, `doc/roadmap/qtranslate/legacy-plan.md`, and quoted Russian UI strings. Review headings and paragraphs manually; a raw grep can produce false positives for quoted labels.
- Search for `doc/plan.md` and `plan.md` references. Active docs should point to the roadmap; only the archive and historical notes may point to the old plan.
- Confirm `git diff --name-only` contains only documentation, `AGENTS.md`, and the approved comment
  line in `src/platform/selectiongrabber_win.cpp`. No other source, test, build, or packaging file
  changes.
- Ask the user to spot-check `doc/architecture.md` and `doc/handoff.md`, the two documents most likely to affect future work.
- Do not push without an explicit user request. Follow the commit rules in `AGENTS.md`.

### 11.9. Accepted decisions

| Question | Decision | Reason | Rejected alternative |
|---|---|---|---|
| Documentation language | English for active docs | User request; consistent technical docs; the lead works in English | Keep Russian; translate only the architecture; translate everything including `README.ru.md` |
| `README.ru.md` | Keep Russian | It is the user-facing Russian localisation and must stay in sync with `README.md` | Translate it; remove it |
| Code comments | One approved comment line; everything else unchanged | Separate task; avoids unrelated code churn; the stale path would otherwise point to a deleted file | Translate now |
| Old flat plan | Archive in Russian as `doc/roadmap/qtranslate/legacy-plan.md` | Preserves details and original wording; user choice | Delete it; translate it fully; keep it as the active plan |
| Roadmap location | `doc/roadmap/qtranslate/plan.md` | Project docs live in `doc/`; one map for the project | `docs/`; a separate map for the migration |
| Stage order | Migration first, then old order: Linux, web endpoints, local offline, proofreading, LLM actions, dictionary | User choice; preserves the old plan order | Linux last; migration-only map; features before migration |
| Completed stages | Brief English history in the root; details in the Russian archive | Avoids duplicating 1,488 lines; keeps history | Full translation; no history |
| Legacy manual checks | Record in `doc/handoff.md` as known gaps | Releases already shipped; they do not block new work | New acceptance stage; ignore them |
| Jira key | None | Personal project; user confirmed | Invent a key; ask the user again |
| Commit and push | Follow `AGENTS.md`; no push without explicit request | Project rules; GitHub Actions load | Push every commit; push automatically |
| Verification | Link check, English review, frontmatter check, no code changes except the one approved comment line | Documentation-only migration, except the one approved comment line | Full build and test; not needed for docs |

### 11.10. Risks and mitigations

- **Translation inaccuracies.** Technical English may change a nuance. Keep the Russian archive as the original wording and ask the user to spot-check the architecture and handoff.
- **Broken links after the move.** Update every relative link in the archive and active docs, then run a link check.
- **Mixed language during migration.** The architecture document was mixed while the migration ran; keeping the migration in one stage and prioritising the architecture and handoff limited that period.
- **Stale `AGENTS.md`.** It is loaded in every session. Update it in stage 1 and search for old paths.
- **Archive mistaken for the active plan.** Add a clear English header and list the archive in the map README and `AGENTS.md`.
- **Translation volume.** The active docs total roughly 4,000 lines. Split the work into tasks; start with the architecture and handoff, then the design notes, then `i18n/README.md`.
- **Linux stage may block.** The old order puts Linux first after migration. It needs a Linux machine and CI. If it is blocked, the lead asks the user whether to start independent stages earlier.
- **Release process references.** `doc/handoff.md` and `doc/code-signing.md` mention the old plan. Update them during migration.
- **Quoted Russian UI strings.** English docs may need to quote a Russian label. Allow quoted strings; do not treat them as unfinished translation.
- **Machine-only translation.** It can be inaccurate. Use human-reviewed technical English.
- **Git history and releases.** Do not push without an explicit request. Do not create a release during the migration.

### 11.11. Open items

- **Branch.** The user decided to continue on `main`; no separate branch was created.
- **Commit and push policy.** The lead asks and follows `AGENTS.md`. No push without an explicit request.
- **Archive name and location.** The archive is `doc/roadmap/qtranslate/legacy-plan.md`; stage 1 moved the file there.
- **Translation glossary.** Use technical English and preserve identifiers, commands, paths, and product names. The user can spot-check and request terminology changes.
- **No Jira key.** Confirmed by the user. The lead must not ask for a Jira number.
- **Stage order.** Migration first, then the old order. Confirmed by the user. If Linux is blocked, the lead may ask to start independent stages earlier.
