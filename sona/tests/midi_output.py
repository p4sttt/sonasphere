"""Measure live transport bytes at a process-owned native virtual MIDI destination."""

from contextlib import ExitStack
import os
from pathlib import Path
from queue import Empty, Queue
from statistics import median
import struct
import subprocess
import sys
import tempfile
from threading import Thread
import time


START, CLOCK, STOP = 0xFA, 0xF8, 0xFC
cli, daemon, receiver = (str(Path(path).resolve()) for path in sys.argv[1:])


def launch(stack, *args, **kwargs):
    proc = subprocess.Popen(args, text=True, **kwargs)

    def cleanup():
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()

    stack.callback(cleanup)
    return proc


def check_intervals(stamps, bpm):
    period = 60e9 / bpm / 24
    gaps = [b - a for a, b in zip(stamps, stamps[1:])]
    center = median(gaps)
    print(f"{bpm} BPM: {len(gaps)} intervals, median {center/1e6:.3f} ms, "
          f"range {min(gaps)/1e6:.3f}..{max(gaps)/1e6:.3f} ms")
    assert abs(center - period) < 0.1 * period
    assert abs((stamps[-1]-stamps[0]) / len(gaps) - period) < 0.05 * period
    assert all(gap >= 0 for gap in gaps)
    deviations = sorted(abs(gap-period) for gap in gaps)
    assert deviations[int(0.9 * len(gaps))] < 0.5 * period


def exercise(work, stack):
    env = dict(os.environ, XDG_RUNTIME_DIR=str(work))
    probe = launch(stack, receiver, stdout=subprocess.PIPE)
    lines = Queue()

    def read():
        for line in probe.stdout:
            lines.put(line.strip())
        lines.put(None)

    Thread(target=read, daemon=True).start()
    port = lines.get(timeout=5)
    if port is None:
        if probe.wait() == 77:
            print("native MIDI service unavailable")
            sys.exit(77)
        raise RuntimeError("virtual receiver failed")
    outputs = subprocess.check_output([cli, "--list-midi-outputs"], text=True)
    assert any(row.startswith(port + "\t") for row in outputs.splitlines()), outputs
    unknown = subprocess.run([cli, "--midi-clock", "missing"], capture_output=True, text=True)
    assert unknown.returncode and "unknown MIDI output" in unknown.stderr

    def packet(expected):
        line = lines.get(timeout=3)
        assert line is not None, "virtual receiver exited"
        byte, stamp = map(int, line.split())
        assert byte == expected, (hex(expected), hex(byte))
        return stamp

    def stopped():
        deadline = time.monotonic() + .4
        while True:
            byte, _ = map(int, lines.get(timeout=max(0, deadline - time.monotonic())).split())
            if byte == STOP:
                return
            assert byte == CLOCK and time.monotonic() < deadline

    def quiet():
        try:
            extra = lines.get(timeout=0.22)
        except Empty:
            return
        raise AssertionError(f"unexpected MIDI data: {extra}")

    server = launch(stack, daemon, "--name", "midi", "--output", str(work / "record.wav"), env=env)
    for _ in range(300):
        if (work / "sonasphere/bitvm-midi.sock").is_socket():
            break
        assert server.poll() is None
        time.sleep(.01)
    args = [cli, "--name", "midi", "--midi-clock", port]
    song = work / "tempo.sona"
    song.write_text("a = clip { parallel = [[-]], tempo = 120_bpm, meter = 1/4, duration = 1_bar }\n"
                    "b = clip { parallel = [[-]], tempo = 1_cps, meter = 6/8, duration = 1_bar }\n"
                    "play clip { sequential = [a, b] }\n")
    finite = launch(stack, *args, str(song), env=env)
    packet(START)
    pulses = [packet(CLOCK) for _ in range(96)]
    end = packet(STOP)
    assert finite.wait(5) == 0
    check_intervals(pulses[:25], 120)
    check_intervals(pulses[24:] + [end], 180)
    quiet()

    one_shot = launch(stack, *args, env=env, stdin=subprocess.PIPE)
    one_shot.stdin.write("p = [-]\nplay p\n")
    one_shot.stdin.flush()
    packet(START)
    packet(CLOCK)
    one_shot.stdin.close()
    stopped()
    assert one_shot.wait(5) == 0
    quiet()

    editor = launch(stack, *args, env=env, stdin=subprocess.PIPE, stderr=subprocess.PIPE)
    def enter(text):
        editor.stdin.write(text + "\n")
        editor.stdin.flush()

    enter("tempo = 120_bpm\nmeter = 1/4\np = [-]\nplay p\n:abort")
    quiet()
    enter("play p")
    packet(START)
    first = packet(CLOCK)
    enter("play p\nplay clip { tempo = 60_bpm, parallel = [[-]] }")
    pulses = [first] + [packet(CLOCK) for _ in range(26)]
    enter(":stop")
    pulses += [packet(CLOCK) for _ in range(21)]
    end = packet(STOP)
    check_intervals(pulses[:25], 120)
    check_intervals(pulses[24:] + [end], 60)
    quiet()

    enter("play p")
    packet(START)
    packet(CLOCK)
    enter(":abort")
    stopped()
    quiet()

    enter("instrument dc(level=0.25) { ret level }\nhold = [dc { length=2_s }]\nplay hold")
    packet(START)
    packet(CLOCK)
    probe.terminate()
    probe.wait(3)
    # leave time for another send, then check the one diagnostic and orderly exit.
    time.sleep(.35)
    enter(":abort")
    editor.stdin.close()
    assert editor.wait(5) == 0
    errors = editor.stderr.read()
    assert errors.count("MIDI Clock disabled") == 1 and "deadline missed" not in errors, errors
    server.terminate()
    assert server.wait(3) == 0
    samples = (work / "record.wav").read_bytes()[44:]
    audible = sum(abs(left) > .01 for left, _ in struct.iter_unpack("<ff", samples))
    assert audible >= 48000 * .22, f"audio stopped with MIDI: {audible} audible frames"
    print("start, finite end, superseded play, quantized stop, abort and disconnect passed")


with tempfile.TemporaryDirectory(prefix="sona-midi-", dir="/tmp") as tmp, ExitStack() as stack:
    exercise(Path(tmp), stack)
