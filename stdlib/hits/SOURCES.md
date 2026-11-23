# Источники звуков

Этот файл устанавливается вместе с WAV в `share/sonasphere/stdlib/hits`.
У записей каждого банка свои условия распространения.

## tr505

Progsounds, Roland TR-505 Samples Pack. Коллекция Oramics указывает Public Domain.
Использованы `tr505-kick.wav`, `tr505-snare.wav`, `tr505-hihat-closed.wav`,
`tr505-hihat-open.wav`, `tr505-clap.wav` и `tr505-rim.wav`.
Для Sonasphere подрезаны края записей, выровнены уровни и переименованы файлы.
[Страница коллекции и исходные WAV](https://oramics.github.io/sampled/DM/TR-505/)

## tr808

Michael Fischer (Technopolis), Roland TR-808 Rhythm Composer Sound Sample Set 1.0.0, 1994.
Дистрибутив TidalCycles помечен CC0 1.0. Использованы `bd8/BD5050.WAV`, `sd8/SD5050.WAV`,
`ch8/CH.WAV`, `oh8/OH50.WAV`, `cp8/CP.WAV` и `rs8/RS.WAV`.
Для Sonasphere подрезаны края записей, выровнены уровни и переименованы файлы.
[Источник](https://github.com/tidalcycles/sounds-tr808-fischer/tree/85fbecf1bec32553395625ea659e2a56dfd7c0e1) · [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/)

## tr909

Janne G:son Berg записал свою Roland TR-909 в 2005 году. Нарезка и публикация на
Freesound — altemark, коллекция TR-909 JGB pack. Использованы публичные MP3-превью высокого
качества. Для Sonasphere они декодированы в PCM16 WAV, подрезаны по краям, выровнены по уровню
и переименованы. Эти шесть файлов распространяются по [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).

| Файл | Исходная запись |
|---|---|
| kick.wav | [bd17.wav](https://freesound.org/people/altemark/sounds/26503/) |
| snare.wav | [sn21.wav](https://freesound.org/people/altemark/sounds/26694/) |
| closed_hat.wav | [ch12.wav](https://freesound.org/people/altemark/sounds/26531/) |
| open_hat.wav | [oh07.wav](https://freesound.org/people/altemark/sounds/26649/) |
| clap.wav | [clp20.wav](https://freesound.org/people/altemark/sounds/26571/) |
| rim.wav | [rs03.wav](https://freesound.org/people/altemark/sounds/26672/) |

## round, snap, boom_bap и trap

`round` и `snap` синтезированы для Sonasphere. `boom_bap` и `trap` собраны
для Sonasphere из описанных выше записей TR-505 и TR-808. В `trap` бочка
синтезирована с нуля. Обработанные банки и генераторы Sonasphere распространяются
по лицензии проекта GNU GPL v2. Генераторы в исходной поставке —
`stdlib/synthesize_drums.py` и `stdlib/synthesize_hiphop.py`.
