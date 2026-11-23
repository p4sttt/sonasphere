# Редактирование .sona в Vim и VS Code

Оба редактора запускают установленный `sona-lsp` и передают ему текст открытых буферов по stdio. Сначала [соберите и установите Sonasphere](../README.md#установка). В терминале, из которого стартует редактор, проверьте путь к серверу.

```sh
command -v sona-lsp
```

Установочный префикс содержит стандартную библиотеку в `share/sonasphere/stdlib`. При разработке можно использовать сервер непосредственно из сборки, добавив `$PWD/build/sona` в `PATH` из корня репозитория.

## Vim

Нужен обычный Vim 9 с `+job`, `+channel` и `+timers`. Установите клиент yegappan/lsp и скопируйте конфигурацию из корня Sonasphere.

```sh
git clone https://github.com/yegappan/lsp ~/.vim/pack/downloads/opt/lsp
cp editors/vim/sona.vim ~/.vim/sona.vim
```

Подключите конфигурацию в `~/.vimrc`.

```vim
filetype on
source ~/.vim/sona.vim
```

Откройте `vim examples/beat.sona`. Команда `:set filetype?` покажет `sona`, а `:echo LspServerReady()` после запуска вернёт `v:true`. Дополнение вызывается в режиме вставки клавишами Ctrl-X Ctrl-O. Для перехода используйте `:LspGotoDefinition`, для просмотра ошибок — `:LspDiag show`.

## VS Code

Для сборки локального пакета нужны Node.js 22 и npm. Эти команды собирают и устанавливают расширение из корня репозитория.

```sh
cd editors/vscode
npm ci
npx --yes @vscode/vsce@3.6.2 package --allow-missing-repository --follow-symlinks
code --install-extension ./sona-0.1.2.vsix
cd ../..
code examples/beat.sona
```

Готовый VSIX также устанавливается командой **Extensions: Install from VSIX…**. В правой части строки состояния появится язык **Sona**. В `examples/beat.sona` редактор подсветит, например, команду `play`, величину `2_cps` и имя модуля в `studio::bd`. Цвета задаёт выбранная тема. Если VS Code запущен из Dock и не видит сервер, укажите абсолютный путь из `command -v sona-lsp` в пользовательской настройке `sona.serverPath` и выполните **Developer: Reload Window**. Для дополнения служит команда **Trigger Suggest**, для перехода — **Go to Definition** (F12), для ошибок — панель **Problems**.

### Выравнивание дорожек

В [drum_banks.sona](../examples/drum_banks.sona) вызовите **Format Document** или выделите строки дорожек и вызовите **Format Selection**. Для соседних однострочных паттернов одинаковой длины расширение выровняет пробелами имена, знаки `=` и запятые между ячейками. Вложенный `sub { ... }` займёт один столбец. Пустая строка разделяет группы дорожек.

Чтобы выравнивать дорожки при сохранении, добавьте в настройки VS Code следующий раздел. Размер отступа задаёт `editor.tabSize`.

```json
"[sona]": {
    "editor.defaultFormatter": "sonasphere.sona",
    "editor.formatOnSave": true,
    "editor.detectIndentation": false,
    "editor.insertSpaces": true,
    "editor.tabSize": 4
}
```

## Проверка на композиции

1. В [beat.sona](../examples/beat.sona) поставьте курсор на `bd` в выражении `studio::bd` и перейдите к определению. Откроется поле `bd = kicks[0]` в установленном `drums.sona`.
2. Вернитесь в композицию. Временно сотрите `bd` после `studio::` и вызовите дополнение. Среди полей кита будут `bd` и `tick`. Выберите `bd`.
3. Замените `tempo = 2_cps` на `tempo = 2_Hz`. Ещё до сохранения редактор покажет ошибку единицы темпа. Верните `2_cps` — ошибка исчезнет.
4. Поставьте курсор на `beat` внутри `parallel = [beat]`. Переход вернёт к определению паттерна в этом же файле.

При вводе сервер учитывает параметры, предыдущие локальные определения, открытые киты, импортированные модули и имена из прелюдии. У встроенных примитивов вроде `sine` нет определения в исходниках .sona. Модуль ищется рядом с импортирующим файлом, затем в stdlib. Открытый буфер модуля имеет приоритет перед его содержимым на диске. Анализ проверяет композицию и заголовки используемых WAV, не запускает bitvmd и не воспроизводит звук.

Сквозная проверка установленного сервера запускается из корня исходников.

```sh
python3 sona/tests/lsp.py "$(command -v sona-lsp)"
```
