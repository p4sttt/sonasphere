"""Exercise the installed monitor and a second player against a private live daemon."""

import argparse
import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time
from contextlib import contextmanager


def resize(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


class Output:
    def __init__(self, master):
        self.fd = master
        self.pending = b""

    def expect(self, pattern):
        deadline = time.monotonic() + 6
        while pattern not in self.pending:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self.fd], [], [], remaining)[0]:
                raise AssertionError(f"missing {pattern!r} in {self.pending[-1800:]!r}")
            data = os.read(self.fd, 65536)
            assert data, f"unexpected end of output waiting for {pattern!r}"
            self.pending += data
        _, _, self.pending = self.pending.partition(pattern)


@contextmanager
def monitor(command, env, work):
    master, slave = pty.openpty()
    try:
        resize(slave, 24, 80)
        before = termios.tcgetattr(slave)
        with subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave, env=env, cwd=work) as child:
            screen = Output(master)
            try:
                screen.expect(b"\x1b[?1049h")
                screen.expect(b"bitvmd rehearsal | monitor")
                yield child, screen
                screen.expect(b"\x1b[?25h\x1b[?1049l")
                if child.returncode:
                    screen.expect(b"lost connection to bitvmd")
                # darwin clears its transient pendin flag on the next canonical read.
                os.write(master, b"next command\n")
                assert select.select([slave], [], [], 1)[0]
                assert os.read(slave, 80) == b"next command\n"
                after = termios.tcgetattr(slave)
                assert after == before, (before, after)
            finally:
                if child.poll() is None:
                    child.kill()
    finally:
        os.close(slave)
        os.close(master)


def check(bindir, work, device):
    env = dict(os.environ, XDG_RUNTIME_DIR=str(work), PATH=str(bindir))
    ctl = [bindir / "bitvmctl", "--name", "rehearsal"]
    player = [*ctl, "--client", "42"]
    cmd = [*ctl, "monitor"]
    daemon_args = [bindir / "bitvmd", "--name", "rehearsal"]
    if not device:
        daemon_args += ["--output", work / "session.wav"]

    def run(args, **kwargs):
        return subprocess.run(args, cwd=work, env=env, capture_output=True, timeout=8, **kwargs)

    with subprocess.Popen(daemon_args, env=env, cwd=work) as daemon:
        try:
            deadline = time.monotonic() + 6
            while run([*ctl, "status"]).returncode:
                if daemon.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("named daemon did not start")
                time.sleep(0.03)
            plain = run([*ctl, "status"], check=True).stdout
            assert plain.startswith(b"welcome/1 ") and b" status ok " in plain and b"\x1b" not in plain
            pipe = run(cmd, input=b"q")
            assert pipe.returncode and not pipe.stdout and b"requires a terminal" in pipe.stderr

            # a persistent tone lets us check the same node before and after closing the monitor.
            (work / "tone.bvg").write_text(
                "graph tone\n%s = sin_osc.ar 220\n%y = mul.ar %s 0.01\nout.ar 0 %y %y\n"
            )
            (work / "tone.bvs").write_text(
                "call def.load graph=@tone.bvg\n"
                "@now group.new id=0x2a000001 add=tail target=0\n"
                "@now node.new id=0x2a000002 def=1 add=tail target=0x2a000001\n"
            )
            run([*player, "run", "tone.bvs"], check=True)
            tree = run([*ctl, "tree"], check=True).stdout.split(b" tree ok ")[1]
            with monitor(cmd, env, work) as (child, screen):
                screen.expect(b"synth 2a000002 run  parent 2a000001  def 1")
                resize(screen.fd, 9, 22)
                screen.expect(b"Tree 1/3")
                os.write(screen.fd, b"jj")
                screen.expect(b"Tree 3/3")
                screen.expect(b"synth 2a000002 run")
                os.write(screen.fd, b"k")
                screen.expect(b"Tree 2/3")
                resize(screen.fd, 5, 17)
                screen.expect(b"q quit | resize")
                resize(screen.fd, 24, 80)
                screen.expect(b"RT queue")
                os.write(screen.fd, b"q")
                assert child.wait(3) == 0
            assert run([*ctl, "tree"], check=True).stdout.split(b" tree ok ")[1] == tree
            with monitor(cmd, env, work) as (child, screen):
                screen.expect(b"synth 2a000002 run")
                run([*player, "send", "@1 node.run id=0x2a000002 run=0"])
                screen.expect(b"Late dropped 1")
                # watch inherits this test player's idle range and receives its end events.
                with subprocess.Popen([*player, "watch"], cwd=work, env=env,
                                      stdout=subprocess.PIPE) as watcher:
                    try:
                        stream = Output(watcher.stdout.fileno())
                        stream.expect(b"welcome/1 ")
                        run([*ctl, "send", "@now node.free ids=0x2a000001"], check=True)
                        stream.expect(b" n_end id=0x2a000002")
                    finally:
                        watcher.terminate()
                screen.expect(b"Synths 0  Groups 1")
                # exercise a full sona performance while the monitor stays connected.
                song = Path(__file__).resolve().parents[1] / "examples/first.sona"
                with subprocess.Popen([bindir / "sona", "--name", "rehearsal", song], cwd=work, env=env) as music:
                    try:
                        screen.expect(b"  def ")
                        assert music.wait(12) == 0
                    finally:
                        if music.poll() is None:
                            music.kill()
                screen.expect(b"Synths 0  Groups 1")
                child.send_signal(signal.SIGINT)
                assert child.wait(3) == 0
            with monitor(cmd, env, work) as (child, screen):
                screen.expect(b"Tree 1/1")
                daemon.terminate()
                assert daemon.wait(5) == 0
                assert child.wait(3) != 0
        finally:
            if daemon.poll() is None:
                daemon.terminate()
                daemon.wait(5)
    if not device:
        raw = (work / "session.wav").read_bytes()[44:]
        assert max(abs(left) for left, _ in struct.iter_unpack("<ff", raw)) > 0.009
    print("installed monitor: playback, late bundle, resize, scroll, quit, interrupt and disconnect passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("prefix", type=Path)
    parser.add_argument("--device", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mon-", dir="/tmp") as tmp:
        check(args.prefix.resolve() / "bin", Path(tmp), args.device)
