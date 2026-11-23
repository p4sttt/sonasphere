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
    example = Path(__file__).resolve().parents[1] / "examples/beat.sona"
    shutil.copyfile(example, work / "beat.sona")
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
