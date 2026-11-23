"""Exercise an installed Sonasphere prefix from a private working directory."""

import math
import os
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time


def check_wave(path, expected_frames=None):
    raw = path.read_bytes()
    header = struct.Struct("<4sI8sIHHIIHH4sI")
    size = len(raw) - header.size
    if header.unpack_from(raw) != (
        b"RIFF", len(raw) - 8, b"WAVEfmt ", 16, 3, 2, 48000, 384000, 8, 32, b"data", size
    ):
        raise ValueError(f"{path.name}: invalid stereo float32 WAV header")
    if expected_frames is not None and size != expected_frames * 8:
        raise ValueError(f"{path.name}: expected {expected_frames} frames, got {size // 8}")
    peak = 0.0
    for left, right in struct.iter_unpack("<ff", memoryview(raw)[header.size:]):
        if not math.isfinite(left) or left != right:
            raise ValueError(f"{path.name}: invalid stereo samples")
        peak = max(peak, abs(left))
    if peak < 0.01:
        raise ValueError(f"{path.name}: expected audible drums, got peak {peak}")
    print(f"{path.name}: {size // 8} stereo frames, 48000 Hz, peak {peak:.4f}")


def check_install(prefix, work):
    bindir = prefix / "bin"
    examples = Path(__file__).resolve().parents[1] / "examples"
    for name in ("beat.sona", "breakcore.sona", "drum_banks.sona", "genre_fx.sona"):
        shutil.copyfile(examples / name, work / name)
    env = {"PATH": str(bindir), "XDG_RUNTIME_DIR": str(work)}

    def run(*args, **kwargs):
        return subprocess.run(args, cwd=work, env=env, check=True, timeout=20, **kwargs)

    # plain stdin preserves unicode, continuation and the last command at eof.
    piped = run("sona", input="notes = [\nmissing\n]\n:конец", capture_output=True, text=True)
    if piped.stdout or piped.stderr.count("error:") != 2 or not all(
        fragment in piped.stderr for fragment in ("unknown name 'missing'", "<repl>:2:1", "unknown command ':конец'")
    ):
        raise RuntimeError(f"unexpected pipe output: {piped.stdout!r} {piped.stderr!r}")
    incomplete = run("sona", input="notes = [\n", capture_output=True, text=True)
    if incomplete.stdout or "error:" not in incomplete.stderr:
        raise RuntimeError(f"incomplete command at eof: {incomplete}")
    run("sona", "--render", "offline.wav", "beat.sona")
    check_wave(work / "offline.wav", expected_frames=24000)

    run("sona", "--render", "breakcore.wav", "breakcore.sona")
    # four bars at 192 bpm, a 78 ms echo, and a 115 ms room tail.
    check_wave(work / "breakcore.wav", expected_frames=249264)
    data = (work / "breakcore.wav").read_bytes()[44:]
    peak = max(abs(left) for left, _ in struct.iter_unpack("<ff", data))
    tail = data[240000 * 8:]
    if peak >= 1 or not any(abs(left) > 0.001 for left, _ in struct.iter_unpack("<ff", tail)):
        raise ValueError("expected headroom and an audible breakcore tail")

    # exercise all six pads of every new bank and the four effect graphs after installation.
    for name, frames in (("drum_banks", 480000), ("genre_fx", 613841)):
        run("sona", "--render", f"{name}.wav", f"{name}.sona")
        check_wave(work / f"{name}.wav", expected_frames=frames)
    audio = (work / "drum_banks.wav").read_bytes()[44:]
    bar_bytes = 96000 * 8
    bars = [audio[i:i + bar_bytes] for i in range(0, len(audio), bar_bytes)]
    if len(set(bars)) != 5:
        raise ValueError("the five drum banks must produce distinct bars")
    if any(not 0.05 < max(abs(left) for left, _ in struct.iter_unpack("<ff", bar)) < 1 for bar in bars):
        raise ValueError("expected an audible bar with headroom in every kit")

    # each isolated quarter must sound identical under its long and short names.
    banks = []
    for bank in ("round", "snap"):
        hits = []
        for names in ("bd, sd, hh, oh", "kick, snare, closed_hat, open_hat"):
            (work / "layout.sona").write_text(
                f"import drums::{bank} as box\n"
                f"with box as verse {{ beat = [{names}] }}\n"
                "play clip { parallel = [verse::beat], duration = 1_bar }\n"
            )
            run("sona", "--render", "layout.wav", "layout.sona")
            hits.append((work / "layout.wav").read_bytes()[44:])
        if hits[0] != hits[1]:
            raise ValueError(f"{bank}: aliases changed the sound")
        banks.append(hits[0])
    for frame in range(0, 96000, 24000):
        # compare the first 40 ms of each attack.
        start, end = frame * 8, (frame + 1920) * 8
        attacks = [[left for left, _ in struct.iter_unpack("<ff", bank[start:end])] for bank in banks]
        if min(max(map(abs, attack)) for attack in attacks) < 0.05:
            raise ValueError(f"missing drum at frame {frame}")
        difference = sum((a - b) ** 2 for a, b in zip(*attacks)) / 1920
        if difference < 0.001:
            raise ValueError(f"kits sound too similar at frame {frame}")

    # a partial install must diagnose its own missing library even if the source tree exists.
    incomplete = work / "incomplete/bin"
    incomplete.mkdir(parents=True)
    shutil.copy2(bindir / "sona", incomplete)
    missing = subprocess.run(
        [incomplete / "sona", "--render", "missing.wav", "beat.sona"],
        cwd=work, env=env, timeout=20, stderr=subprocess.PIPE, text=True,
    )
    if missing.returncode != 1 or "cannot open module" not in missing.stderr or "prelude.sona" not in missing.stderr:
        raise RuntimeError(f"incomplete install did not diagnose the missing prelude: {missing.stderr}")

    # redirect daemon output to a wav so autostart also works without an audio device.
    launcher = work / "bitvmd"
    launcher.write_text(
        '#!/bin/sh\n'
        'echo $$ > daemon.pid\n'
        'exec "$INSTALLED_DAEMON" --output live.wav "$@" 2>daemon.log\n'
    )
    launcher.chmod(0o700)
    env.update(PATH=f"{work}:{bindir}", INSTALLED_DAEMON=str(bindir / "bitvmd"))
    pidfile = work / "daemon.pid"
    try:
        run("sona", "--name", "install", "beat.sona")
        status = run("bitvmctl", "--name", "install", "status", stdout=subprocess.PIPE, text=True)
        if " status ok " not in status.stdout:
            raise RuntimeError(f"missing status reply: {status.stdout}")
    finally:
        if pidfile.exists():
            pid = int(pidfile.read_text())
            try:
                os.kill(pid, signal.SIGTERM)
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    os.kill(pid, 0)
                    time.sleep(0.02)
                raise RuntimeError("installed bitvmd did not stop")
            except ProcessLookupError:
                pass
        log = work / "daemon.log"
        if log.exists():
            sys.stderr.write(log.read_text())
    check_wave(work / "live.wav")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="sona-install-", dir="/tmp") as temp:
        check_install(Path(sys.argv[1]).resolve(), Path(temp))
