# examples

Примеры композиций `.sona` появятся после разработки языка (`docs/architecture.md`).

`offline/ping.bvs` и `offline/ping.bvg` — партитура и DSP-граф bitvm, не требующие sona:

```bash
build/bitvm/bitvm-render --duration 2 examples/offline/ping.bvs build/ping.wav
```

`offline/sample.bvs` загружает синтезированный для примера стереосэмпл `pluck.wav`
(PCM16, 24 кГц) и воспроизводит его через `play_buf` при частоте движка.
Команды для WAV и живого демона приведены [в README](../README.md#воспроизвести-сэмпл).
