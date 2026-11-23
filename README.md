# Sonasphere

Sonasphere — разрабатываемая среда для live coding музыки в духе Sonic Pi, Strudel и TidalCycles.
Проект написан на C++23 и работает на Linux и macOS. Интерфейс — CLI.

Музыкальный язык **sona** отвечает за композицию, паттерны и темп, а аудиодвижок **bitvm** — за
DSP-графы и точное исполнение команд. Их связывает отдельный протокол; язык не зависит от движка,
а движок не знает о музыкальном синтаксисе.

## Текущее состояние

- [x] Протокол bitvm v0.2: бинарный кодек, текстовая форма, проверка команд и графов, каталог юнитов,
  локальный IPC на Linux и macOS;
- [x] Ядро движка: DSP-графы, дерево узлов, аудио- и контрольные шины, расписание с точностью до сэмпла
  и очереди между control- и audio-потоками;
- [x] Offline-рендер текстовых и бинарных партитур в память или float32 WAV, утилита `bitvm-render`;
- [x] Воспроизведение партитур через системный аудиовыход Mac (Core Audio) и Linux (ALSA);
- [x] Студийный стереовыход bitvmd в JACK и граф PipeWire через совместимость с JACK. [Подключение к DAW](bitvm/README.md#студийный-выход-jack-и-pipewire)
- [x] Чтение состояния движка и ожидание немедленных команд клиента во время воспроизведения;
- [x] Живой аудиосервер `bitvmd` и клиент `bitvmctl` для нескольких одновременных соединений;
- [x] 20 DSP-юнитов, включая осцилляторы, шум, огибающие, фильтры, задержку, реверберацию, стереопанораму
  и воспроизведение многоканальных сэмплов с учётом частоты файла;
- [x] Клиентская библиотека sona, автозапуск демона и восстановление графов, буферов, шин и групп;
- [x] Построение инструментов на C++, календарь с упреждением и сменой партии со следующего
  доступного такта, проверка метронома по WAV;
- [x] [Спецификация языка sona](docs/language.md);
- [x] [Редактирование в Vim и VS Code](docs/editors.md) с диагностикой, дополнением имён и переходом к определению;
- [x] Язык sona и интерактивный REPL. Голоса, сэмплы, киты, клипы и эффекты с автоматизацией можно менять во время игры;
- [x] Редактирование UTF-8 в терминале и история команд, включая многострочные определения. [Клавиши REPL](sona/README.md#клавиши-repl);
- [x] Два барабанных кита с общими именами ударов, дисторшн, эхо и короткая реверберация. [Пример брейккора](examples/breakcore.sona);
- [x] Синхронизация внешней драм-машины или DAW по MIDI Clock во время игры. [Подключение и команды транспорта](sona/README.md#midi-clock).
- [x] Исполнение `.sona`, слежение за изменениями файлов, сохранение и загрузка сессий, рендер композиций;
- [x] Установка CLI и стандартной библиотеки из исходного архива Meson на macOS и Linux.

## Установка

На macOS установите инструменты командной строки Xcode и зависимости Homebrew:

```sh
brew install meson ninja pkgconf json-c libsndfile
```

На Ubuntu 24.04:

```sh
sudo apt-get install g++-14 meson ninja-build pkg-config libjson-c-dev libedit-dev libasound2-dev libsndfile1-dev
export CXX=g++-14
```

Из корня репозитория или распакованного архива `sonasphere-*.tar.xz` выполните:

```sh
meson setup build-install --prefix="$HOME/.local" --buildtype=release -Dtests=disabled
meson compile -C build-install
meson install -C build-install
export PATH="$HOME/.local/bin:$PATH"
```

В `bin` установятся `sona`, `sona-lsp`, `bitvmd`, `bitvmctl` и `bitvm-render`, в
`share/sonasphere/stdlib` — модули `prelude`, `drums`, `fx` и сэмплы ударных. Для новых терминалов добавьте
этот `export PATH` в настройки оболочки. Пример ниже копирует композицию в отдельный каталог,
импортирует установленный кит `drums::studio` и записывает полсекунды стереозвука:

```sh
demo=$(mktemp -d)
cp examples/beat.sona "$demo/beat.sona"
(cd "$demo" && sona --render beat.wav beat.sona)
```

Для живого исполнения запустите `sona "$demo/beat.sona"`. При первом подключении `sona`
запустит `bitvmd` через `PATH`.

## Сыграть в REPL

После сборки из корня проекта запустите:

```sh
PATH="$PWD/build/bitvm:$PATH" build/sona/sona
```

Введите три строки. Низкая нота вступит в начале такта, две короткие высокие — в его последней четверти.

```sona
tempo = 0.5_cps
beat = [tone {110_Hz}, -, -, sub {tone {440_Hz}, tone {660_Hz}}]
play beat
```

Измените определение `beat` и снова введите `play beat`. Новый сет начнётся на первом доступном такте.
`:stop` даст последним голосам доиграть, `:abort` заглушит текущий сет сразу. Ctrl+D завершает REPL.
Для двухтактовой композиции с басом и пульсом вставьте в REPL [пример целиком](examples/first.sona).

## Сыграть или сохранить файл

Из корня проекта после сборки выполните:

```sh
export PATH="$PWD/build/bitvm:$PATH"
build/sona/sona examples/first.sona
build/sona/sona --watch examples/first.sona
build/sona/sona --render build/first.wav examples/first.sona
```

Первая команда доиграет композицию и завершится. В режиме `--watch` сохраните правку в редакторе:
новая версия начнётся со вступления на ближайшем доступном такте. Ctrl+C завершает слежение.
Последняя команда записывает четыре секунды стереозвука при 48 кГц на виртуальных часах.

В REPL команда `:save "set.sona"` запишет последний вступивший сет в редактируемый файл.
Команда `:load "set.sona"` проверит его определения и подготовит запуск с начала.

## Сборка

Нужны компилятор и стандартная библиотека с поддержкой используемых возможностей C++23
(включая `std::expected`), Meson **1.3.0+**, Ninja, pkg-config, pthreads, json-c 0.15+ для LSP и libedit для интерактивного CLI. На macOS libedit входит в SDK.
На Mac сборка проверена с Apple Clang 17 и macOS SDK 26.2.
Зависимости для полной сборки на Mac можно установить командой
`brew install meson ninja pkgconf json-c libsndfile googletest`.

Дополнительные зависимости управляются опциями Meson:

| Зависимость | Опция | По умолчанию | Назначение |
|-------------|-------|--------------|------------|
| libsndfile | `sndfile` | `enabled` | Загрузка аудиофайлов через `buf.load` |
| CoreMIDI (macOS SDK) или alsa-lib (Linux) | `midi` | `auto` | MIDI Clock на выбранный выход из живой сессии sona |
| GoogleTest | `tests` | `auto` | Тесты, если библиотека найдена |
| alsa-lib | `alsa` | `auto` | Вывод на устройство PCM `default` в Linux |
| AudioToolbox (в составе macOS SDK) | `coreaudio` | `auto` | Вывод через системное устройство macOS |

Для сборки и обязательного включения тестов:

```bash
meson setup build -Dtests=enabled
meson compile -C build
meson test -C build --print-errorlogs
```

Без GoogleTest, libsndfile и ALSA можно собрать движок и рендерер так:

```bash
meson setup build-minimal -Dtests=disabled -Dsndfile=disabled -Dalsa=disabled -Dmidi=disabled
meson compile -C build-minimal
```

Запись WAV не требует libsndfile; при `-Dsndfile=disabled` недоступна загрузка аудиофайлов.

## Сыграть ноту через живой сервер

В первом терминале из корня репозитория запустите сервер. Он использует системный аудиовыход.

```bash
build/bitvm/bitvmd
```

Во втором терминале выполните:

```bash
build/bitvm/bitvmctl status
build/bitvm/bitvmctl play examples/offline/ping.bvg
build/bitvm/bitvmctl tree
```

`play` загружает граф, использует выданные сервером номер определения и диапазон узлов и запускает ноту.
В примере прозвучит синус 440 Гц с короткой огибающей. Для графа с бесконечным звучанием
прослушивание ограничено одной секундой. После него в дереве остаётся корневая группа. Завершите
сервер сочетанием Ctrl+C. Для записи такого же сеанса в стереофайл запустите демон с
`--output build/live.wav`. Заголовок WAV завершается при остановке.

Для своих команд используйте `bitvmctl send 'call status'`, `bitvmctl run FILE` или
`bitvmctl run -` (текст со стандартного ввода до EOF). В файле пути `graph=@...` и `buf.load path=...`
отсчитываются от его каталога. Клиент печатает хендшейк, ответы и события в текстовой форме
протокола. `watch` держит соединение открытым для событий, доступных этому клиенту.

`--name NAME` выбирает отдельный сервер у обеих программ. `bitvmctl --client ID` запрашивает
прежний диапазон. Протокол указывает фактически выданный номер в `WELCOME`. По умолчанию
узлы и ресурсы переживают отключение. Команда `reset` освобождает объекты выданного диапазона,
а опция демона `--free-on-disconnect` делает это при закрытии каждого соединения.
`bitvmd --trace` показывает обмен сообщениями в stderr.

## Воспроизвести сэмпл

В `examples/offline/sample.bvs` команда `buf.load` загружает стереофайл `pluck.wav`
(24 кГц, 0.2 с). Граф `sample.bvg` читает оба канала, сохраняет высоту звука
и завершает узел на последнем отсчёте. Для записи в стерео 48 кГц выполните:

```bash
build/bitvm/bitvm-render --duration 0.2 examples/offline/sample.bvs build/sample.wav
```

Для живого воспроизведения запустите отдельный свежий сервер
`build/bitvm/bitvmd --name samples`, затем во втором терминале выполните:

```bash
build/bitvm/bitvmctl --name samples --client 1 run examples/offline/sample.bvs
```

Партитура рассчитана на первый буфер (0), первое определение (1) и диапазон клиента 1.
Сервер можно остановить после звучания. Опция `--output build/live-sample.wav`
записывает сеанс с начальной и конечной тишиной. Загрузка WAV требует libsndfile.

## Прослушать партитуру

После сборки запустите пример из корня репозитория.

```bash
build/bitvm/bitvm-render --play examples/offline/ping.bvs
```

Прозвучат три ноты. На Mac вывод идёт на устройство, выбранное в **Настройки системы → Звук → Выход**.
На Linux используется ALSA PCM `default`, в том числе настроенный через PipeWire или PulseAudio.
Для сборки только с offline-выводом укажите `-Dcoreaudio=disabled -Dalsa=disabled`.

## Попробовать offline-рендер

Из корня репозитория после сборки:

```bash
build/bitvm/bitvm-render --duration 2 examples/offline/ping.bvs build/ping.wav
```

Результат — двухсекундный стереофайл `build/ping.wav`, 48 кГц, float32: три короткие ноты
440, 660 и 880 Гц. Пример состоит из [партитуры `ping.bvs`](examples/offline/ping.bvs) и
[DSP-графа `ping.bvg`](examples/offline/ping.bvg). Это текстовые форматы bitvm; рендерер читает
также бинарные партитуры `.bvsb`. Пути к графам и аудиофайлам разрешаются относительно партитуры.

Флаги `--sample-rate` и `--channels` меняют формат выхода. Без `--duration` рендер заканчивается
через секунду после последнего бандла.

## Тесты

Протокол, движок и клиентская среда имеют отдельные наборы тестов.

```bash
meson test -C build --suite shared --print-errorlogs
meson test -C build --suite bitvm --print-errorlogs
meson test -C build --suite sona --print-errorlogs
```

Сборка с AddressSanitizer и UndefinedBehaviorSanitizer выполняется следующими командами.

```bash
meson setup build-asan -Dtests=enabled -Db_sanitize=address,undefined
meson compile -C build-asan
meson test -C build-asan --print-errorlogs
```

Проверки декодера и текстового парсера с libFuzzer требуют Clang:

```bash
CXX=clang++ meson setup build-fuzz -Dfuzz=true -Db_sanitize=address,undefined
meson compile -C build-fuzz
meson test -C build-fuzz --suite fuzz --print-errorlogs
```

В чистом Git-дереве `meson dist -C build` создаёт архив в `build/meson-dist`, пересобирает
его, запускает тесты сборки и проверяет установку. После установки в отдельный префикс
проверку CLI можно повторить командой `python3 tests/installed_cli.py "$HOME/.local"`.
Она запускает пример с импортом стандартного кита, проверяет WAV, автозапуск демона,
ответ на `status` и звук, записанный демоном. Аудиоустройство для этой проверки не требуется.

[GitHub Actions workflow `tests`](.github/workflows/tests.yml) при push в `main` собирает проект
из архива на Ubuntu 24.04 с GCC 14 и macOS 26 с Apple Clang, запускает тесты и проверяет
установленный CLI из отдельного каталога. Для ручного запуска выберите **Actions → tests → Run workflow**.

## Устройство репозитория

| Каталог | Содержимое |
|---------|------------|
| [`shared/`](shared/README.md) | Общий протокол bitvm: команды, кодеки, GraphDef, каталог и транспорт |
| [`bitvm/`](bitvm/README.md) | Аудиодвижок, offline-рендерер, демон `bitvmd` и клиент `bitvmctl` |
| [`sona/`](sona/README.md) | Клиент протокола, зеркало сцены, построитель графов и музыкальный планировщик |
| [`stdlib/`](stdlib/README.md) | Инструменты, барабанные киты, эффекты и переходы |
| [`examples/`](examples/README.md) | Композиция для REPL, партитуры bitvm и стереосэмпл |
| [`docs/`](docs/) | Архитектура, протокол и результаты этапов |

В audio-потоке запрещены аллокации, освобождение памяти, мьютексы, ввод-вывод и исключения.
Все ресурсы и команды готовятся на control-стороне. Зависимость sona ограничена протоколом
`bitvm_proto_dep`; код аудиодвижка ей недоступен.

## Документация и разработка

- [Архитектура, принятые решения и дорожная карта](docs/architecture.md)
- [Протокол bitvm v0.2 и форматы `.bvg`, `.bvs`, `.bvsb`](docs/protocol.md)
- [Правила работы с репозиторием](AGENTS.md)

Синтаксис sona описан в [спецификации языка](docs/language.md). Новые возможности реализуются по этапам
из дорожной карты; архитектурные решения и изменения протокола отражаются в документации.

## Лицензия

[GNU General Public License, version 2](LICENSE).
