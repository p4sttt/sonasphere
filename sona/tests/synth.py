import math
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import time
import wave


SONA = pathlib.Path(sys.argv[1]).resolve()
LANGUAGE = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")
DAEMON = pathlib.Path(sys.argv[3]).resolve()
RATE = 48_000


def pcm16(path, values, rate=RATE):
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, rate, 0, "NONE", ""))
        output.writeframes(struct.pack(f"<{len(values)}h", *(round(x * 32767) for x in values)))


def audio(path):
    data = path.read_bytes()
    offset = 12
    while offset + 8 <= len(data):
        tag, size = struct.unpack_from("<4sI", data, offset)
        offset += 8
        if tag == b"data":
            floats = struct.unpack_from(f"<{size // 4}f", data, offset)
            assert all(math.isfinite(x) for x in floats)
            return floats[::2]
        offset += size + size % 2
    raise AssertionError("missing data chunk")


def amplitude(data, hz):
    phases = [math.tau * hz * i / RATE for i in range(len(data))]
    real = sum(x * math.cos(p) for x, p in zip(data, phases))
    imag = sum(x * math.sin(p) for x, p in zip(data, phases))
    return 2 * math.hypot(real, imag) / len(data)


def close(actual, expected, tolerance=0.0002):
    assert abs(actual - expected) <= tolerance, (actual, expected)


with tempfile.TemporaryDirectory(prefix="sona-synth-") as temporary:
    directory = pathlib.Path(temporary)
    output = directory / "out.wav"

    def run(text):
        program = directory / "patch.sona"
        program.write_text(text)
        output.unlink(missing_ok=True)
        return subprocess.run(
            [SONA, "--render", output, program], capture_output=True, text=True, timeout=10
        )

    def render(text):
        result = run(text)
        assert result.returncode == 0, (text, result.stderr)
        return audio(output), result.stderr

    def synth(expression, definitions="", length="200_ms"):
        return render(f"""import synth as s
{definitions}
inst patch() {{
    ret s::voice {{ signal = {expression}, length = {length} }}
}}
play patch {{}}
""")[0]

    additive, _ = render("""import synth::sine
import synth::voice
source harmonics(freq) {
    ret sine(freq) + 0.3 * sine(freq * 2) + 0.1 * sine(freq * 3)
}
inst patch(freq = 220_Hz) {
    ret voice { signal = harmonics(freq), length = 200_ms, gain = 0.5 }
}
play patch {}
""")
    for hz, expected in [(220, 0.5), (440, 0.15), (660, 0.05), (880, 0)]:
        close(amplitude(additive, hz), expected)
    for expression in ("s::triangle(220_Hz)", "s::pulse(220_Hz, width = 0.25)"):
        assert amplitude(synth(expression), 220) > 0.5
    low_q = synth("s::lowpass(s::saw(110_Hz), cutoff = 880_Hz, resonance = 0.707)")
    high_q = synth("s::lowpass(s::saw(110_Hz), cutoff = 880_Hz, resonance = 4)")
    assert amplitude(high_q[4800:], 880) > 4 * amplitude(low_q[4800:], 880)

    plain = synth("s::sine(220_Hz)")
    assert synth("s::sine(220_Hz + 0_Hz * s::sine(440_Hz))") == plain
    assert synth("s::sine(220_Hz, phase = 0_rad * s::sine(440_Hz))") == plain
    fm = synth("s::sine(220_Hz + 100_Hz * s::sine(110_Hz))")
    pm = synth("s::sine(220_Hz, phase = 1_rad * s::sine(110_Hz))")
    assert amplitude(fm, 330) > 0.2 and amplitude(pm, 330) > 0.2
    assert max(abs(x - y) for x, y in zip(fm, pm)) > 0.5
    transient = synth("s::sine(220_Hz, phase = 1_rad * s::sine(110_Hz) * s::perc(5_ms, 50_ms))")
    assert transient[3000:] == plain[3000:]

    pcm16(directory / "vowel-a.wav", [0.25] * RATE + [0.5] * RATE)
    sample = 'raw = sample { "vowel-a.wav" }'
    fraction = synth("s::grains(raw, position = 0.6, size = 80_ms, density = 25_Hz)", sample)
    seconds = synth("s::grains(raw, position = 1200_ms, size = 80_ms, density = 25_Hz)", sample)
    early = synth("s::grains(raw, position = 600_ms, size = 80_ms, density = 25_Hz)", sample)
    assert fraction == seconds
    close(fraction[1920], 0.5)
    close(early[1920], 0.25)
    close(fraction[0], 0)
    assert fraction[200] > 0
    for frame in (1919, 1920, 1921, 3839, 3840, 3841, 5760):
        reference = sum(
            0.25 * (1 - math.cos(math.tau * (frame - start) / 3839))
            for start in range(0, frame + 1, 1920)
            if frame - start < 3840
        )
        close(fraction[frame], reference)

    moving = synth(
        "s::grains(raw, position = 0.6, size = 80_ms, "
        "density = 20_Hz + 10_Hz * s::sine(5_Hz))",
        sample,
    )
    accumulator, starts = 1, []
    for frame, value in enumerate(moving):
        if accumulator >= 1:
            starts.append(frame)
            accumulator -= 1
        accumulator += (20 + 10 * math.sin(math.tau * 5 * frame / RATE)) / RATE
        if frame % 7 == 0:
            expected = sum(
                0.25 * (1 - math.cos(math.tau * (frame - start) / 3839))
                for start in starts
                if frame - start < 3840
            )
            close(value, expected)
    assert len(starts) == 4 and starts[1] - starts[0] < RATE / 20

    for speed, expected in [(1, 0.25), (2, 0.5)]:
        pitched = synth(
            f"s::grains(raw, position = 950_ms, size = 80_ms, density = 0_Hz, speed = {speed})",
            sample,
        )
        close(pitched[1920], expected)
    for position in ("0.35 + 0.25 * s::sine(5_Hz)", "0.35"):
        latched = synth(
            f"s::grains(raw, position = {position}, size = 80_ms, density = 0_Hz, speed = 0)",
            sample,
        )
        close(latched[1920], 0.25)

    phases = [math.tau * i / 2048 for i in range(2048)]
    pcm16(
        directory / "basic-shapes.wav",
        [0.8 * math.sin(p) for p in phases]
        + [0.8 * math.cos(p) for p in phases]
        + [-0.8 * math.sin(p) for p in phases],
    )
    bank = 'waves = s::wavetable { "basic-shapes.wav", frame_size = 2048 }'
    first = synth("s::table_osc(waves, 220_Hz, position = 0)", bank)
    last = synth("s::table_osc(waves, 220_Hz, position = 1)", bank)
    quarter = synth("s::table_osc(waves, 220_Hz, position = 0.25)", bank)
    scan = synth("s::table_osc(waves, 220_Hz, position = 0.5 + 0.5 * s::sine(5_Hz))", bank)
    close(amplitude(first, 220), 0.8)
    for i in range(0, len(first), 7):
        phase = math.tau * 220 * i / RATE
        sine, cosine = math.sin(phase) * 0.8, math.cos(phase) * 0.8
        position = math.sin(math.tau * 5 * i / RATE)
        close(first[i], sine)
        close(last[i], -sine)
        close(quarter[i], 0.5 * (sine + cosine))
        edge = sine if position < 0 else -sine
        close(scan[i], abs(position) * edge + (1 - abs(position)) * cosine)

    adsr = """import synth as s
shape = s::adsr { attack = 20_ms, attack_shape = s::env::sqrt,
                 decay = 20_ms, decay_shape = step, sustain = 0.4,
                 release = 20_ms, release_shape = fadein { power = 2 } }
inst patch(env = shape) { ret s::voice { signal = 1, envelope = env } }
"""
    early_release, _ = render(adsr + "play patch { gate = 5_ms }")
    assert len(early_release) == 1200
    close(early_release[240], 0.5)
    close(early_release[720], 0.375)
    held, _ = render(adsr + "play patch { gate = 50_ms }")
    close(held[1500], 1)
    close(held[2000], 0.4)
    close(held[2880], 0.3)
    jump, _ = render(
        adsr + "play patch { env = shape { attack = 0_ms, decay = 0_ms }, gate = 50_ms }"
    )
    close(jump[0], 0.4)
    pluck, _ = render(adsr + "play patch { env = s::env::pluck, gate = 500_ms }")
    assert len(pluck) == 4416

    for attack in (20, 40):
        shape = f"shape {{ attack = {attack}_ms, attack_shape = exponential {{ curve = -4 }} }}"
        shaped, _ = render(adsr + f"play patch {{ env = {shape}, gate = 80_ms }}")
        close(shaped[attack * RATE // 2000], math.expm1(-2) / math.expm1(-4))

    for gate, warning in [("", True), ("gate = cell", False)]:
        part = f"lead = [patch {{ {gate} }}, sub {{ patch {{ {gate} }}, - }}, -, -]"
        _, stderr = render(adsr + f"{part}\nplay clip {{ par = [lead], dur = 2_bars }}")
        assert stderr.count("warning:") == (2 if warning else 0), stderr
        if warning:
            assert "500_ms in `lead`" in stderr and "250_ms in `lead`" in stderr, stderr
            assert "120_bpm in 4/4 -> 2_s per bar" in stderr, stderr
            assert "4 equal cells -> sub divides by 2 -> 250_ms per cell" in stderr, stderr

    for code, message in [
        ("inst bad() { ret 1 }\nplay bad {}", "expected Voice"),
        ("source bad() { ret 1 }", "expected Signal"),
        ("process bad() { ret 1 }", "requires a signal input"),
        ("import synth as s\ninst bad() { ret s::voice { signal = s::sine(1_rad) } }", "Frequency"),
        (adsr + "play patch {}", "requires a gate duration"),
        (adsr + "play patch { gate = 1_Hz }", "seconds or cell"),
    ]:
        bad = run(code)
        assert bad.returncode == 1 and message in bad.stderr, bad.stderr
        assert not output.exists()

    # render the four complete examples from the approved design with synthetic fixtures.
    section = LANGUAGE.split("### Четыре метода синтеза", 1)[1].split("### Огибающая", 1)[0]
    examples = re.findall(r"```sona\n(.*?)\n```", section, re.S)
    assert len(examples) == 4
    for example in examples:
        definitions, line = example.split("\nplay ", 1)
        rendered, _ = render(definitions + f"\nline = {line}\nplay clip {{ par = [line], dur = 2_bars }}")
        assert len(rendered) == 4 * RATE
        assert max(abs(x) for x in rendered) > 0.001
        live_syntax = run(example)
        assert "no finite end" in live_syntax.stderr, live_syntax.stderr

    definitions = "\n".join(example.split("\nplay ", 1)[0].split("\n", 1)[1] for example in examples)
    voices = ", ".join(
        f"{name} {{ gate = 100_ms, length = 120_ms }}"
        for name in ("bass", "bell", "cloud", "pad")
    )
    concert = f"import synth as s\n{definitions}\nplay clip {{ seq = [{voices}] }}\n"
    offline, _ = render(concert)

    def trim(data):
        start = next(i for i, x in enumerate(data) if x != 0)
        stop = next(i for i, x in enumerate(reversed(data)) if x != 0)
        return data[start:len(data) - stop]

    # a short socket path also fits sockaddr_un on macOS.
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="ss-") as runtime:
        runtime = pathlib.Path(runtime)
        env = dict(os.environ, XDG_RUNTIME_DIR=str(runtime))
        recording = runtime / "live.wav"
        log = runtime / "daemon.log"
        with log.open("w") as stderr:
            daemon = subprocess.Popen(
                [DAEMON, "--name", "synth", "--output", recording], env=env, stderr=stderr
            )
            try:
                socket = runtime / "sonasphere" / "bitvm-synth.sock"
                for _ in range(300):
                    if socket.exists() or daemon.poll() is not None:
                        break
                    time.sleep(0.01)
                assert socket.exists(), log.read_text()
                actual = subprocess.run(
                    [SONA, "--name", "synth", directory / "patch.sona"],
                    env=env, capture_output=True, text=True, timeout=10,
                )
                assert actual.returncode == 0, actual.stderr
                repl = subprocess.run(
                    [SONA, "--name", "synth"], env=env, text=True, capture_output=True, timeout=10,
                    input="""import synth as s
inst silent() {
    ret s::voice { signal = s::saw(110_Hz), envelope = s::env::pluck, gain = 0 }
}
lead = [silent {}, -, -, -]
play lead
:abort
""",
                )
                assert repl.returncode == 0 and "error:" not in repl.stderr, repl.stderr
                assert repl.stderr.count("warning:") == 1, repl.stderr
                assert "implicit gate of 500_ms in `lead`" in repl.stderr, repl.stderr
            finally:
                if daemon.poll() is None:
                    daemon.terminate()
                daemon.wait(timeout=5)
        assert daemon.returncode == 0, log.read_text()
        assert trim(audio(recording)) == trim(offline)
