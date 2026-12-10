# QTranslate

[![build](https://github.com/youkaicat/QTranslate/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/youkaicat/QTranslate/actions/workflows/build.yml)

Лёгкий десктопный переводчик. Живёт в системном трее, переводит выделенный текст в
любой программе по глобальной горячей клавише и умеет сразу заменять выделение переводом в
активном поле ввода.

> **Статус:** 0.14.0 выпущен. Доступны установщик для Windows, портативный архив и пакеты Linux.
> Что изменилось — в [заметках к релизу 0.14.0](doc/releases/0.14.0.md).

[English](README.md) | **Русский**

## Основные возможности

- **Ctrl+Q** переводит выделенный текст в компактном окне рядом с курсором.
- **Ctrl+Shift+Q** переводит выделенный текст и заменяет им выделение в активном поле ввода —
  удобно для ответов в чатах.
- **Ctrl+W** открывает главное окно с переведённым выделением.
- **Проверка текста** — отдельное окно (трей → **Check text…**): два провайдера, LanguageTool и
  модель AI, подсвечивают орфографические, грамматические и пунктуационные ошибки; можно заменить
  одну ошибку, все или скопировать исправленный текст. Две необязательные горячие клавиши проверяют
  выделение в другом приложении. Подробнее — в разделе [«Использование»](#использование).
- Google Translate (бесплатный endpoint или Cloud API) и DeepL (API-ключ или неофициальный
  бесплатный веб-режим), а также OpenRouter или другой OpenAI-совместимый провайдер — и ещё 7
  провайдеров, большинство без ключа: MyMemory, Mozhi, Yandex, Bing, Reverso, DuckDuckGo и
  LibreTranslate. Настройка — в разделе
  [«Провайдеры перевода»](#провайдеры-перевода).
- Автоопределение исходного языка, умное переключение на дополнительный язык, кэш переводов в
  памяти и автоперевод при наборе.
- Системный или ручной HTTP/SOCKS5-прокси с необязательной авторизацией.
- Интерфейс на 15 языках (русский, английский, испанский, немецкий, французский, португальский,
  итальянский, польский, украинский, турецкий, китайский, японский, корейский, арабский, хинди),
  автозагрузка и портативный INI-режим.

## Скриншоты

<p align="center">
  <img src="docs/screenshots/main-window.png" alt="Главное окно переводчика" width="620">
</p>

<p align="center">
  <img src="docs/screenshots/popup-translation.png" alt="Перевод во всплывающем окне по Ctrl+Q" width="560">
</p>

<p align="center">
  <img src="docs/screenshots/settings-translation.png" alt="Настройки перевода" width="49%">
  <img src="docs/screenshots/settings-hotkeys.png" alt="Настройки горячих клавиш" width="49%">
</p>

## Скачивание и установка

Последняя сборка — на странице [Releases](https://github.com/youkaicat/QTranslate/releases/latest):

- **[`qtranslate-0.14.0-win64-setup.exe`](https://github.com/youkaicat/QTranslate/releases/download/v0.14.0/qtranslate-0.14.0-win64-setup.exe)**. Устанавливает QTranslate для текущего
  пользователя без прав администратора; по умолчанию создаёт ярлык в меню «Пуск» и включает
  автозагрузку, ярлык на рабочем столе — по желанию. Добавляет деинсталлятор. При удалении
  настройки в `%APPDATA%\qtranslate` сохраняются.
- **[`qtranslate-0.14.0-win64.zip`](https://github.com/youkaicat/QTranslate/releases/download/v0.14.0/qtranslate-0.14.0-win64.zip)**. Распакуйте и запустите
  `bin\qtranslate.exe`; установка и права администратора не нужны. Архив самодостаточен: Qt и
  runtime MSVC уже включены.
Установщик пока не подписан кодом, поэтому Windows SmartScreen может показать предупреждение.

Пакеты Linux собираются для Debian 13 (trixie):
**[`qtranslate-0.14.0-linux-x86_64.tar.gz`](https://github.com/youkaicat/QTranslate/releases/download/v0.14.0/qtranslate-0.14.0-linux-x86_64.tar.gz)**,
**[`qtranslate_0.14.0_amd64.deb`](https://github.com/youkaicat/QTranslate/releases/download/v0.14.0/qtranslate_0.14.0_amd64.deb)**,
и
**[`qtranslate-0.14.0-x86_64.AppImage`](https://github.com/youkaicat/QTranslate/releases/download/v0.14.0/qtranslate-0.14.0-x86_64.AppImage)**
(если FUSE недоступен, запускайте с `--appimage-extract-and-run`).
Им нужен glibc 2.38 или новее, на Astra Linux 1.8.7 они не работают.
Astra Linux поддерживается отдельной нативной сборкой:
`qtranslate-<version>-linux-x86_64-astra.tar.gz` и `qtranslate_<version>_amd64.deb` (то же имя
файла, что у trixie-пакета, но собрано против Qt 6.10.2 и glibc 2.36 Astra); это локальные
проверочные артефакты, CI их не публикует. Сборка и упаковка — в разделе
[«Linux»](#linux-0130).

## Использование

```
qtranslate [--minimized] [--verbose]
qtranslate [--minimized] [--verbose] --translate-popup|--translate-main|--translate-inplace|--proofread-selection
```

- `Ctrl+Q` — перевести выделение во всплывающем окне рядом с курсором.
- `Ctrl+Shift+Q` — перевести выделение и заменить им текст в активном поле ввода.
- `Ctrl+W` — открыть главное окно с переведённым выделением.
- `Ctrl+Enter` — перевести текст в главном окне.
- **Трей → Check text…** открывает отдельное немодальное окно проверки текста; **Настройки → Text
  checking** задают провайдера (LanguageTool или AI), язык и категории, а также свой URL
  LanguageTool. Окно подсвечивает ошибки и умеет заменить одну, заменить все или скопировать
  исправленный текст; каждая замена — один шаг undo. В окне перевода проверки нет,
  `proofreading/enabled` — единственный переключатель. Две необязательные горячие клавиши (по
  умолчанию пустые) проверяют выделение в другом приложении: одна показывает результат в поп-апе,
  другая сразу заменяет выделение исправленным текстом; `--proofread-selection` использует поп-ап.
- Настройки, выбор сервиса, «Показать окно», **Check text…** и «Выход» доступны в меню трея. Горячие клавиши,
  языки, прокси, автозагрузка и ключи API настраиваются в **Настройках**.
- Пока на переднем плане полноэкранное приложение, глобальные горячие клавиши автоматически
  освобождаются, поэтому игры получают Ctrl+Q/Ctrl+W. Это можно выключить в
  **Настройки → Горячие клавиши**; **Трей → «Приостановить горячие клавиши»** отключает их вручную.
- `--translate-popup`, `--translate-main`, `--translate-inplace` и `--proofread-selection` запускают
  четыре сценария в уже работающем экземпляре (или стартуют его). Опции взаимоисключающие; это
  переносимый способ привязать действие к ярлыку рабочего стола и основной путь для Wayland — см.
  [«Linux»](#linux-0130).
- `--minimized` запускает программу скрытой в трее; `--verbose` пишет подробный лог. В Windows это
  `%LOCALAPPDATA%\qtranslate\qtranslate.log`, в Linux —
  `$XDG_STATE_HOME/qtranslate/qtranslate.log` (`~/.local/state/...`, если переменная не задана).
- Настройки: `%APPDATA%\qtranslate\qtranslate.ini` в Windows и
  `$XDG_CONFIG_HOME/qtranslate/qtranslate.ini` в Linux (`~/.config/...`, если переменная не задана).
- Портативный режим: положите пустой `qtranslate.ini` рядом с `qtranslate.exe`, и программа будет
  использовать его вместо `%APPDATA%\qtranslate\qtranslate.ini`.

## Провайдеры перевода

- **Google Translate** — бесплатный публичный endpoint или Cloud Translation API с ключом. Режим
  выбирается в **Настройки → Сервисы → Google Translate**.
- **DeepL** — официальный API с ключом или неофициальный бесплатный веб-режим без ключа. Оба
  режима находятся в **Настройки → Сервисы → DeepL**.
- **Бесплатные веб-сервисы** — MyMemory — бесплатный API без ключа; Mozhi, Yandex web, Bing web,
  Reverso и DuckDuckGo — неофициальные эндпоинты без ключа. **LibreTranslate** работает с сервером,
  который вы указываете в **Настройки → Сервисы → LibreTranslate**: своему серверу ключ не нужен,
  хостинговому может понадобиться необязательный ключ. Все они доступны по умолчанию, как и любой
  другой провайдер; неофициальные могут ограничивать частоту, меняться или переставать работать.
  Google и DeepL остаются основными провайдерами.
- **Сервис резервного перевода** — один необязательный бесплатный веб-сервис, который один раз
  повторяет неудачный запрос (**Настройки → Перевод → Сервис резервного перевода**). Он выключен по
  умолчанию и используется только при повторяемой ошибке (ключ, квота, лимит частоты, сеть или
  таймаут); цикла нет, а при неудаче резервного сервиса показывается исходная ошибка. Текст
  отправляется и резервному сервису.
- **OpenAI-совместимый провайдер** — по умолчанию используется [OpenRouter](https://openrouter.ai)
  (`https://openrouter.ai/api/v1`). OpenRouter **требует ключ**; у него есть бесплатные модели,
  например `openrouter/free`, и платные. Вставьте ключ, при необходимости измените модель и
  нажмите **Загрузить модели**.
  В то же поле адреса сервера можно вписать любой OpenAI-совместимый endpoint: OpenAI
  (`https://api.openai.com/v1`), TeamRouter, LM Studio, llama.cpp или локальный Ollama. Имя модели
  должно совпадать с тем, которое отдаёт этот сервер.

### Ollama (локально, без ключа)

1. Установите [Ollama](https://ollama.com) для Windows, macOS или Linux.
2. Запустите её и скачайте модель, например:
   ```bat
   ollama pull bonsai-2:latest
   ```
3. В QTranslate откройте **Настройки → AI → Провайдер с поддержкой OpenAI** и укажите:
   - Адрес сервера: `http://localhost:11434/v1`
   - API-ключ: оставьте пустым
   - Модель: имя из `ollama list`, например `bonsai-2:latest`
4. Нажмите **Загрузить модели** или введите имя вручную, затем **OK**. В списке сервисов выберите
   **«Локальная LLM»**.

Ollama обычно слушает `http://localhost:11434`; если сервер не запущен, выполните `ollama serve`.
OpenAI-совместимый API находится по пути `/v1`.
Подробнее: [Ollama OpenAI compatibility](https://docs.ollama.com/api/openai-compatibility).

## Сборка

### Windows

Требования:

- Windows 10/11, 64-бит
- Qt 6.5 или новее (разработка ведётся на Qt 6.12) с MSVC 2022 x64
- CMake 3.19 или новее
- Visual Studio 2022 (MSVC)

Откройте `CMakeLists.txt` в Qt Creator или соберите из *x64 Native Tools Command Prompt*:

```bat
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64
cmake --build build/release
ctest --test-dir build/release --output-on-failure
```

С CMake старше 3.22 каталог Qt `bin` должен быть в `PATH`, чтобы `ctest` нашёл DLL Qt. Тесты
собираются по умолчанию; `-DQTRANSLATE_BUILD_TESTS=OFF` отключает их.

Чтобы собрать артефакты релиза (портативный ZIP и установщик для текущего пользователя),
установите [Inno Setup 6.3+](https://jrsoftware.org/isinfo.php) и выполните:

```powershell
./packaging/windows/package.ps1 -BuildDir build/release
```

Результат — в `build/artifacts`. Workflow CI
[`.github/workflows/build.yml`](.github/workflows/build.yml) запускает те же шаги на
`windows-latest` с Qt 6.8.3 LTS. Пуш тега вроде `v0.11.0` публикует GitHub Release с этими
файлами; версия тега должна совпадать с версией в `CMakeLists.txt`.

### Linux (0.14.0)

QTranslate собирается, компонуется и проходит 53 теста (44 общих и 9 платформенных Linux) в Debug
и Release с `-Wall -Wextra` и без предупреждений на Debian 13 (trixie, Qt 6.8.2) и Astra Linux
1.8.7 (Qt 6.10.2). X11 — полная цель: глобальные горячие клавиши, захват выделения, замена на
месте, автозагрузка, четыре CLI-команды и работа в трее реализованы. Wayland ограничен: портал
`GlobalShortcuts`, если он есть в рабочем окружении, ручное копирование, CLI-команды и явные
предупреждения; синтетического ввода нет. Для значка в трее GNOME нужно расширение AppIndicator.

Сборка и тесты на Debian 13 (список пакетов — `packaging/linux/trixie-packages.txt`, его же
используют Dockerfile и CI):

```bash
sudo apt install build-essential cmake ninja-build git ca-certificates
grep -vE '^[[:space:]]*(#|$)' packaging/linux/trixie-packages.txt | \
  xargs sudo apt install -y --no-install-recommends
cmake -S . -B build/linux-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux-release
xvfb-run -a ctest --test-dir build/linux-release --output-on-failure
```

`xvfb-run` нужен `xauth`, а `tst_hotkeysequence` открывает окно, поэтому у обычного `ctest` нет
дисплея. Для упаковки нужен Debian 13 (trixie). На хосте trixie запустите скрипт после сборки выше:

```bash
./packaging/linux/package.sh --build-dir build/linux-release --output-dir build/artifacts-linux
```

На другом хосте собирайте и упаковывайте в контейнере из `packaging/linux/trixie.Dockerfile`;
сборка должна использовать Qt из контейнера в отдельном каталоге:

```bash
docker build -f packaging/linux/trixie.Dockerfile -t qtranslate-trixie .
docker run --rm -v "$PWD:/src" -w /src -e HOME=/tmp \
  --user "$(id -u):$(id -g)" qtranslate-trixie bash -c '
  cmake -S . -B build/linux-trixie -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/usr &&
  cmake --build build/linux-trixie &&
  ./packaging/linux/package.sh --build-dir build/linux-trixie --output-dir build/artifacts-linux'
```

Скрипт собирает портативный архив, нативный `.deb`, AppImage и `SHA256SUMS-linux.txt`; `.deb`
собирается `dpkg-buildpackage` в чистой копии, а не из подготовленного вручную дерева, а
`--skip-appimage` нужен только для явного офлайн-прогона. На Astra Linux собирайте нативно с
Qt 6.10.2 и `--target astra` — получатся `-astra.tar.gz`, `qtranslate_<version>_amd64.deb` и
`SHA256SUMS-linux-astra.txt`:

```bash
./packaging/linux/package.sh --target astra --build-dir build/linux-release --output-dir build/artifacts-linux
```

Пакетам trixie нужен glibc 2.38+, на Astra Linux 1.8.7 они не работают; для этого и существует
нативная сборка Astra.

Репозиторий — ещё и нативный source package Debian: в `debian/` лежат control-файлы и правила
`dh`. Чтобы собрать `.deb` напрямую, из корня репозитория:

```bash
DEB_BUILD_OPTIONS="parallel=$(nproc) nocheck nodoc" dpkg-buildpackage -rfakeroot -us -uc
```

`dpkg-buildpackage` кладёт в родительский каталог `.deb`, `.dsc`, `.tar.xz`, пакет `-dbgsym`,
`.buildinfo` и `.changes` (`dpkg-buildpackage` 1.21 в Astra не принимает завершающую `.` — в
команде её нет). Отладочные символы остаются в пакете `-dbgsym` и не публикуются. `nocheck`
пропускает 53 теста, `nodoc` не кладёт `README.Debian` в пакет, `parallel=N` ограничивает
сборку; без `nocheck` правила запускают тесты под `xvfb-run -a`. Зависимости сборки — в
`debian/control`, `dpkg-checkbuilddeps` покажет, чего не хватает.

#### Astra Linux: глобальные горячие клавиши

Защита XPARSEC в X-сервере Astra Linux запрещает пассивные захваты `XGrabKey` непроверенным
бинарникам, поэтому в обычной установке пакета глобальные горячие клавиши не работают, пока
X-сервер не доверяет бинарнику. После установки QTranslate из пакета добавьте
`/usr/bin/qtranslate` в список доверенных клиентов от root:

```bash
sudo mkdir -p /etc/X11/trusted.d
echo '/usr/bin/qtranslate(KBD_R)' | sudo tee /etc/X11/trusted.d/qtranslate
sudo chown root:root /etc/X11/trusted.d/qtranslate
sudo chmod 644 /etc/X11/trusted.d/qtranslate
sudo /usr/bin/fly-set-execid.sh
getfattr -n security.exec_id /usr/bin/qtranslate   # из пакета attr; ожидается 0sEA== (0x10, KBD_R)
```

Перезапустите QTranslate; если X-сервер уже закэшировал список клиентов, перезайдите в сессию.

`KBD_R` разрешает процессу читать и захватывать весь ввод с клавиатуры — ровно то, что
ограничивает XPARSEC. Выдавайте её только root-owned `/usr/bin/qtranslate` из пакета и только по
согласованию с политикой безопасности. Чтобы отозвать, выполните
`sudo setfattr -x security.exec_id /usr/bin/qtranslate` и удалите
`/etc/X11/trusted.d/qtranslate`.

## Известные ограничения

- Захват выделения не работает в окнах процессов, запущенных от имени администратора.
- Бесплатный Google может ответить `HTTP 429`, если ограничит частоту запросов; подождите или
  используйте Google Cloud/DeepL с ключом.
- Режим DeepL free web — неофициальный эндпоинт без API-ключа. Он может ограничивать частоту,
  меняться или перестать работать; официальный DeepL API надёжнее.
- Mozhi, Yandex web, Bing web и Reverso — неофициальные эндпоинты без API-ключа. Они могут
  ограничивать частоту, меняться или переставать работать; MyMemory — бесплатный API без ключа со
  своей квотой и лимитом около 500 байт на запрос. Reverso поддерживает только английский,
  французский, немецкий, испанский, итальянский и русский и не умеет определять исходный язык.
- OpenRouter и другие OpenAI-совместимые провайдеры требуют API-ключ и доступную модель. Качество,
  скорость и стоимость зависят от выбранной модели; у бесплатных моделей жёсткие лимиты.
- Проверка текста включается в **Настройках → Text checking**; отдельного онлайн-гейта нет, там же
  выбирается провайдер **AI** (его адрес, ключ и модель живут на вкладке **AI**). Публичный API
  LanguageTool ограничивает примерно 20 запросов в минуту и 20 000 символов на запрос, а свой
  сервер LanguageTool надёжнее для длинных и частых проверок. Проверяемый текст уходит выбранному
  провайдеру; проверка через LLM — один запрос, поэтому текст длиннее контекста модели сообщается
  как слишком длинный, а не делится на части. Поп-ап заменяет выделение после подтверждения, вторая горячая клавиша — сразу.
  Undo зависит от другого приложения, а при смене активного окна исправленный текст копируется в
  буфер обмена.
- В Windows для захвата выделения по умолчанию используется `Ctrl+C`, а в активном окне Herdr
  Desktop (`herdr-app.exe`) — `Ctrl+Shift+C`. Чтобы отключить исключение для Herdr, закройте
  QTranslate, задайте `herdrCopyWithShift=false` в секции `[app]` файла `qtranslate.ini` и снова
  запустите QTranslate. Захваченное выделение может попасть в историю буфера обмена Windows
  (`Win+V`), даже если включено восстановление буфера.
- В Herdr перевод с заменой и замена при проверке текста помещают результат в буфер обмена, а не
  вставляют его: программа в терминале не видит выделение Herdr, и вставка добавилась бы рядом с
  исходным текстом вместо его замены.
- Установщик пока не подписан кодом.
- Интерфейс на хинди переведён, но в Qt 6.12 нет каталога для хинди, поэтому стандартные диалоги
  Qt остаются на английском.
- В Linux X11 поддерживается полностью. Wayland ограничен: глобальным клавишам нужен портал
  `GlobalShortcuts`; иначе используйте CLI-команды или ярлык рабочего стола, копируйте выделение
  вручную и учитывайте, что режим замены на месте кладёт перевод в буфер обмена. Синтетического
  ввода (`ydotool`/`wtype`) нет.
- В Wayland замена на месте и определение активного окна не гарантируются; Ctrl+Shift+Q копирует
  перевод вместо вставки.
- Для значка в трее GNOME нужно расширение AppIndicator; без трея программа предупреждает и
  оставляет главное окно.
- Секреты Linux хранятся в libsecret, если он доступен и связка ключей запущена; иначе — в файле с
  правами `0600` и предупреждением в настройках.
- Пакетам trixie нужен glibc 2.38+, на Astra Linux 1.8.7 они не работают. Для Astra есть нативные
  `-astra.tar.gz` и `qtranslate_<version>_amd64.deb`.

Переводимый текст отправляется выбранному провайдеру: Google, Yandex, Bing, DeepL, OpenRouter,
MyMemory, Mozhi, Reverso или другому OpenAI-совместимому серверу. Локальный сервер, например
Ollama, оставляет текст на вашей машине. QTranslate не записывает тексты в лог.

## Лицензия

QTranslate — свободное программное обеспечение, распространяемое на условиях GNU General Public
License версии 3 или более поздней (GPL-3.0-or-later): вы можете распространять и/или изменять его
на условиях GNU General Public License, опубликованной Free Software Foundation, либо версии 3
Лицензии, либо (по вашему выбору) любой более поздней версии. Полный текст — в [`LICENSE`](LICENSE).
