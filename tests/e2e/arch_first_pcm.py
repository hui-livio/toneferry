"""Measure local file opens to a private PipeWire FIFO. This is not a hardware timing test."""

import argparse
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import select
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_open import SERVICE, check, environment, owner_pid, wait_for


def first_signal(fd, start, timeout=8):
    """Timestamp receipt of the first stereo S16LE block with signal above the noise floor."""
    deadline = start + timeout
    partial = b""
    while (remaining := deadline - time.monotonic()) > 0:
        if not select.select([fd], [], [], remaining)[0]:
            break
        data = partial + os.read(fd, 8192)
        received = time.monotonic()
        check(data != partial, "PCM stream closed before audio")
        end = len(data) - len(data) % 4
        partial = data[end:]
        if any(abs(value) >= 32 for value in memoryview(data)[:end].cast("h")):
            return (received - start) * 1000
    raise TimeoutError("no non-silent PCM received")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def trial(mode):
    fifo = Path(os.environ["TONEFERRY_TEST_PCM_FIFO"])
    check(fifo.is_fifo() and sys.byteorder == "little", "expected private S16LE FIFO")
    launcher = "/mnt/app/usr/bin/toneferry"
    with TemporaryDirectory() as folder, ExitStack() as stack:
        env = environment(Path(folder), True)
        fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
        stack.callback(os.close, fd)

        def launch(*args):
            process = subprocess.Popen([launcher, *args], env=env, stdout=subprocess.DEVNULL)
            stack.callback(stop, process)
            return process

        if mode == "running":
            primary = launch()
            wait_for(primary, lambda: owner_pid(env) == primary.pid, "instance registration")
            subprocess.run(["dbus-send", "--session", "--print-reply", "--dest=" + SERVICE,
                            "/" + SERVICE.replace(".", "/"), SERVICE + ".GetState"],
                           env=env, check=True, stdout=subprocess.DEVNULL, timeout=5)
        start = time.monotonic()
        opener = launch("/mnt/selected.flac")
        elapsed = first_signal(fd, start)
        if mode == "running":
            check(opener.wait(timeout=4) == 0 and primary.poll() is None, "file forwarding failed")
        else:
            check(opener.poll() is None, "desktop terminated during startup")
        print(elapsed)


def summary(values):
    ordered = sorted(values)
    return {"raw_ms": values, "median_ms": median(values), "p95_ms": ordered[math.ceil(0.95 * len(values)) - 1],
            "min_ms": ordered[0], "max_ms": ordered[-1]}


def measure(base, bundle, count, stage):
    root = Path(__file__).resolve().parents[2]
    sample = root / "assets/audio/sample.flac"
    subprocess.run([root / "scripts/prepare_arch_download.sh", "--release", "--check", bundle], check=True)
    package, = bundle.glob("*.pkg.tar.zst")
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)
    command = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
               "--ro-bind", base, "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--tmpfs", "/run",
               "--tmpfs", "/home", "--dir", "/home/tester", "--tmpfs", "/mnt",
               "--ro-bind", stage, "/mnt/app", "--ro-bind", sample, "/mnt/selected.flac",
               "--ro-bind", root / "scripts/with_ci_audio.sh", "/mnt/audio",
               "--ro-bind", root / "tests/e2e/desktop_open.py", "/mnt/desktop_open.py",
               "--ro-bind", Path(__file__).resolve(), "/mnt/measure.py",
               "--setenv", "HOME", "/home/tester", "--setenv", "PATH", "/usr/bin", "--setenv", "LANG", "C.UTF-8",
               "--chdir", "/tmp", "--", "dbus-run-session", "--", "/mnt/audio", "--pcm-fifo",
               "python3", "-B", "/mnt/measure.py", "--trial"]
    samples = {"startup": [], "running": []}
    for _ in range(count):
        for mode, values in samples.items():
            # Every trial has its own sink, FIFO, D-Bus session and empty desktop profile.
            value = subprocess.check_output([*command, mode], timeout=30, text=True)
            values.append(round(float(value), 3))
    return {"package_sha256": hashlib.sha256(package.read_bytes()).hexdigest(),
            "fixture_sha256": hashlib.sha256(sample.read_bytes()).hexdigest(),
            "endpoint": "launcher to virtual PipeWire FIFO, S16LE stereo 48000 Hz, absolute sample >= 32",
            "runs_per_mode": count, **{mode: summary(values) for mode, values in samples.items()}}


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--trial":
        trial(sys.argv[2])
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("arch_root", type=Path)
        parser.add_argument("download", type=Path)
        parser.add_argument("--runs", type=int, default=20)
        args = parser.parse_args()
        if args.runs < 1:
            parser.error("expected a positive run count")
        with TemporaryDirectory() as directory:
            print(json.dumps(measure(args.arch_root.resolve(), args.download.resolve(), args.runs, Path(directory)),
                             indent=2))
