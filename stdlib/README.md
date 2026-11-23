# Стандартная библиотека sona

При запуске sona загружает `prelude.sona`. Он задаёт 120 BPM, размер 4/4, клеточную сетку,
конечный синусоидальный голос `tone`, эффект `echo` с одной задержанной копией и функцию
`double_hit`. Переходы `fadein` и `fadeout` имеют степень 2.

`import drums::studio` подключает синтезированный кит из `drums.sona`. В нём есть
`deep_kick`, `dry_kick`, массив `kicks`, алиас `bd` и короткий высокий `tick`.
Кит играет без внешних аудиофайлов. Пример для REPL:

```sona
import drums::studio
with studio as verse {
    beat = [bd, tick, dry_kick, sub {tick, tick}]
}
play verse::beat
```

Собственный кит может содержать WAV. Правила путей и импорта приведены в [спецификации](../docs/language.md).
