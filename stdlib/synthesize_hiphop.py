"""Rebuild the boom bap and trap kits from the shipped mono TR-505 and TR-808 hits."""

import math
from pathlib import Path
import struct
import wave

ROOT = Path(__file__).resolve().parent / "hits"
RATE = 44100
PEAKS = {"kick": 0.58, "snare": 0.48, "closed_hat": 0.21, "open_hat": 0.26, "clap": 0.40, "rim": 0.34}


def pitched(bank, pad, speed):
    with wave.open(str(ROOT / bank / f"{pad}.wav"), "rb") as src:
        assert (src.getframerate(), src.getnchannels(), src.getsampwidth()) == (RATE, 1, 2)
        source = [x / 32768 for x, in struct.iter_unpack("<h", src.readframes(src.getnframes()))]
    result = []
    for frame in range(math.ceil((len(source) - 1) / speed)):
        position = frame * speed
        index = int(position)
        result.append(source[index] + (position - index) * (source[index + 1] - source[index]))
    return result


def layer(main, other, gain, delay_ms=0):
    start = round(RATE * delay_ms / 1000)
    main.extend([0.0] * max(0, start + len(other) - len(main)))
    for i, sample in enumerate(other, start):
        main[i] += gain * sample
    return main


def boom_bap(pad):
    # pitch down the sampled kit, then soften and saturate the top end.
    hit = pitched("tr505", pad, 0.80)
    if pad == "kick":
        layer(hit, pitched("tr808", "kick", 1.06)[:round(0.17 * RATE)], 0.55)
    elif pad == "snare":
        layer(hit, pitched("tr808", "clap", 0.88), 0.62, 9)
    elif pad == "clap":
        layer(hit, pitched("tr505", "rim", 0.76), 0.34, 14)
    filtered = 0.0
    for i, sample in enumerate(hit):
        filtered += 0.34 * (sample - filtered)
        hit[i] = round(math.tanh(3.6 * filtered) * 2047) / 2047
    return hit


def trap(pad):
    if pad == "kick":
        hit = []
        for i in range(RATE):
            t = i / RATE
            phase = math.tau * (42 * t + 95 * 0.023 * (1 - math.exp(-t / 0.023)))
            hit.append(math.tanh(1.75 * math.sin(phase)) * math.exp(-t / 0.23))
        return hit
    hit = pitched("tr808", pad, 1.34)
    if pad == "snare":
        layer(hit, pitched("tr505", "clap", 1.22), 1.1, 5)
    elif pad == "clap":
        layer(hit, pitched("tr505", "clap", 1.38), 0.85, 17)
    # keep space between fast hat and snare subdivisions.
    decay = {"closed_hat": 0.024, "open_hat": 0.13, "snare": 0.085, "clap": 0.10, "rim": 0.04}[pad]
    return [sample * math.exp(-i / (RATE * decay)) for i, sample in enumerate(hit)]


def write_hit(folder, pad, samples):
    scale = 32767 * PEAKS[pad] / max(map(abs, samples))
    frames = bytearray()
    for i, sample in enumerate(samples):
        fade = min(1, i / 8, (len(samples) - 1 - i) / 132)
        frames.extend(struct.pack("<h", round(scale * sample * fade)))
    with wave.open(str(folder / f"{pad}.wav"), "wb") as out:
        out.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        out.writeframes(frames)


if __name__ == "__main__":
    for name, design in (("boom_bap", boom_bap), ("trap", trap)):
        directory = ROOT / name
        directory.mkdir(exist_ok=True)
        for pad in PEAKS:
            write_hit(directory, pad, design(pad))
