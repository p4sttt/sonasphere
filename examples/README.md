# examples

[beat.sona](beat.sona) — полусекундный такт с бочкой и щелчком из стандартного кита `drums::studio`.
После установки выполните `sona --render beat.wav examples/beat.sona`.

[breakcore.sona](breakcore.sona) — четыре такта при 192 BPM. На третьем такте та же синкопированная бочка и дробь малого переходят с глубокого `round` на более резкий `snap`. Дисторшн, эхо и комнатная реверберация обрабатывают второй раздел. Из корня проекта выполните `sona --render breakcore.wav examples/breakcore.sona` или сыграйте его через `sona examples/breakcore.sona`.

[first.sona](first.sona) — двухтактовая композиция с басом, высокими ударами и общим эффектом. Запустите её командой `sona examples/first.sona` из корня проекта или запишите четыре секунды стерео командой `sona --render first.wav examples/first.sona`. При 48 кГц соседние высокие удары разделены 24 000 фреймами.

`offline/ping.bvs` и `offline/ping.bvg` — партитура и DSP-граф bitvm, не требующие sona:

```bash
build/bitvm/bitvm-render --duration 2 examples/offline/ping.bvs build/ping.wav
```

`offline/sample.bvs` загружает синтезированный для примера стереосэмпл `pluck.wav`
(PCM16, 24 кГц) и воспроизводит его через `play_buf` при частоте движка.
Команды для WAV и живого демона приведены [в README](../README.md#воспроизвести-сэмпл).
