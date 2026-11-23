"""Check an installed bitvmd against isolated JACK2 and PipeWire graphs on Linux."""

from contextlib import ExitStack
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import wave


def stop(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=5)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
            raise


def check_recording(path, rate):
    with wave.open(str(path)) as wav:
        assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) == (2, 2, rate)
        audio = list(struct.iter_unpack("<hh", wav.readframes(wav.getnframes())))
    # find the scheduled second of stereo tone inside the longer recording.
    sounding = [i for i, (left, right) in enumerate(audio) if max(abs(left), abs(right)) > 20]
    assert sounding and sounding[0] > 0 and sounding[-1] < len(audio) - 1
    tone = audio[sounding[0]:sounding[-1] + 1]
    seconds = len(tone) / rate
    assert abs(seconds - 1) < 0.012, f"audible duration {seconds:.4f}s"
    measured = []
    for channel, expected in enumerate((440, 660)):
        crossings = [i for i in range(1, len(tone)) if tone[i - 1][channel] < 0 <= tone[i][channel]]
        assert len(crossings) > 2
        frequency = (len(crossings) - 1) * rate / (crossings[-1] - crossings[0])
        assert abs(frequency - expected) < 2.5, f"channel {channel + 1}: {frequency:.2f} Hz"
        measured.append(round(frequency, 2))
    print(f"{rate} Hz stereo, {len(tone)} audible frames ({seconds:.5f}s), tones {measured} Hz")


def exercise(prefix, graph, work):
    rate = 44100 if graph == "jack" else 48000
    env = dict(os.environ, XDG_RUNTIME_DIR=str(work), JACK_NO_START_SERVER="1",
               PIPEWIRE_RUNTIME_DIR=str(work))
    prefix_cmd = []
    if graph == "jack":
        env["JACK_DEFAULT_SERVER"] = f"sona-test-{os.getpid()}"
        server_cmd = ["jackd", "--no-realtime", "--name", env["JACK_DEFAULT_SERVER"],
                      "-d", "dummy", "-r", str(rate), "-p", "256"]
    else:
        env.pop("JACK_DEFAULT_SERVER", None)
        env["PIPEWIRE_REMOTE"] = "pipewire-0"
        prefix_cmd = ["pw-jack"]
        server_cmd = ["pipewire"]

    def run(args, **kwargs):
        return subprocess.run(args, cwd=work, env=env, capture_output=True,
                              text=True, timeout=8, **kwargs)

    def wait_for(args, ready, child):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and child.poll() is None:
            result = run(args)
            if result.returncode == 0 and ready(result.stdout):
                return result.stdout
            time.sleep(0.05)
        raise RuntimeError(f"did not reach expected state: {args}")

    with ExitStack() as cleanup:
        def launch(args):
            child = subprocess.Popen(args, cwd=work, env=env)
            cleanup.callback(stop, child)
            return child

        server = launch(server_cmd)
        wait_for(prefix_cmd + ["jack_lsp"], lambda _: True, server)
        daemon_cmd = prefix_cmd + [prefix / "bin/bitvmd", "--backend", "jack", "--name", "studio"]
        daemon = launch(daemon_cmd)
        source = "bitvmd-studio:out_"
        ports = [source + "1", source + "2"]
        wait_for(prefix_cmd + ["jack_lsp"], lambda s: all(p in s.splitlines() for p in ports), daemon)
        ctl = [prefix / "bin/bitvmctl", "--name", "studio"]
        if graph == "pipewire":
            listed = run(["pw-link", "-o"], check=True).stdout
            assert all(p in listed for p in ports), listed
        else:
            run(["jack_bufsize", "32"], check=True)
            run(ctl + ["tree"], check=True)
            run(["jack_bufsize", "512"], check=True)
        status = run(ctl + ["status"], check=True).stdout
        assert f"sample_rate={rate}" in status and "block_size=64" in status, status
        recorder = launch(prefix_cmd + ["jack_rec", "-f", "capture.wav", "-b", "16", "-d", "3", *ports])
        links = wait_for(prefix_cmd + ["jack_lsp", "-c"],
                         lambda s: all(p + "\n   " in s for p in ports), recorder)
        print(links, flush=True)
        tone = work / "tone.bvg"
        tone.write_text("graph tone\n%l = sin_osc.ar 440\n%r = sin_osc.ar 660\nout.ar 0 %l %r\n")
        run(ctl + ["play", tone], check=True)
        assert recorder.wait(timeout=6) == 0
        check_recording(work / "capture.wav", rate)
        # a normal stop releases the ports and allows a fresh client on the same socket.
        stop(daemon)
        assert daemon.returncode == 0, daemon.returncode
        wait_for(prefix_cmd + ["jack_lsp"], lambda s: all(p not in s for p in ports), server)
        daemon = launch(daemon_cmd)
        wait_for(ctl + ["status"], lambda _: True, daemon)
        if graph == "pipewire":
            run(["pw-metadata", "-n", "settings", "0", "clock.force-rate", "44100"], check=True)
            assert daemon.wait(timeout=6) == 1, "a new graph rate requires a new engine"
            daemon = launch(daemon_cmd)
            wait_for(ctl + ["status"], lambda s: "sample_rate=44100" in s, daemon)
        stop(server)
        assert daemon.wait(timeout=6) == 1, "graph loss must fail the daemon"
        missing = run(daemon_cmd)
        assert missing.returncode == 1 and "cannot open JACK client" in missing.stderr, missing


if __name__ == "__main__":
    for backend in ("jack", "pipewire"):
        with tempfile.TemporaryDirectory(prefix="sona-graph-") as directory:
            print(f"Testing {backend}", flush=True)
            exercise(Path(sys.argv[1]).resolve(), backend, Path(directory))
