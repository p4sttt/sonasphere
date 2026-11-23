"""Rebuild the original round and snap one-shots with the Python standard library."""

import math
from pathlib import Path
import random
import struct
import wave

RATE = 48000
ROOT = Path(__file__).resolve().parent / "hits"


def kick(t, snap):
    base, sweep, fall, decay = (66, 130, 0.022, 0.060) if snap else (47, 100, 0.031, 0.120)
    phase = math.tau * (base * t + sweep * fall * (1 - math.exp(-t / fall)))
    body = math.sin(phase)
    if snap:
        body = math.tanh(2.1 * body) + 0.22 * math.sin(3 * phase) * math.exp(-t / 0.024)
    return body * math.exp(-t / decay)


def snare(t, snap, hiss):
    pitch = 212 if snap else 168
    phase = math.tau * pitch * t
    skin = (math.sin(phase) + 0.38 * math.sin(1.56 * phase)) * math.exp(-t / 0.046)
    wire = hiss * math.exp(-t / (0.055 if snap else 0.029))
    return 0.48 * skin + (0.90 if snap else 0.52) * wire


def hat(t, snap, opened, hiss):
    partials = (4993, 6491, 8171, 10453) if snap else (3149, 4721, 6389, 8821)
    metal = sum(math.sin(math.tau * freq * t) for freq in partials) / len(partials)
    decay = (0.071 if snap else 0.091) if opened else (0.013 if snap else 0.020)
    return (0.80 * metal + (0.68 if snap else 0.28) * hiss) * math.exp(-t / decay)


def write_hit(folder, name, snap, duration, peak, seed):
    rng = random.Random(seed)
    previous = 0.0
    samples = []
    for frame in range(round(RATE * duration)):
        t = frame / RATE
        noise = rng.uniform(-1, 1)
        hiss = (noise - previous) * 0.5
        previous = noise
        if name == "kick":
            sound = kick(t, snap)
        elif name == "snare":
            sound = snare(t, snap, hiss)
        else:
            sound = hat(t, snap, name == "open_hat", hiss)
        envelope = min(1, t / 0.0006, (duration - t) / 0.005)
        samples.append(sound * envelope)
    scale = 32767 * peak / max(map(abs, samples))
    with wave.open(str(folder / f"{name}.wav"), "wb") as out:
        out.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        out.writeframes(b"".join(struct.pack("<h", round(x * scale)) for x in samples))


if __name__ == "__main__":
    for bank in ("round", "snap"):
        folder = ROOT / bank
        folder.mkdir(parents=True, exist_ok=True)
        for seed, (name, duration, peak) in enumerate((
            ("kick", 0.33 if bank == "snap" else 0.59, 0.56),
            ("snare", 0.27, 0.48),
            ("closed_hat", 0.10, 0.22),
            ("open_hat", 0.40, 0.28),
        )):
            write_hit(folder, name, bank == "snap", duration, peak, seed)
