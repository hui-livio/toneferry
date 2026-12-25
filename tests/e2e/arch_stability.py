"""Record and verify one continuous offline media-control run on a trusted Arch package."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_media import exercise
from desktop_open import check


ROOT = Path(__file__).resolve().parent.parent.parent
INTERVAL = 30
MAX_GAP = 45
WINDOW = 14 * 86400


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def emit(event, **fields):
    print(json.dumps(dict(event=event, utc_ns=time.time_ns(), **fields)), flush=True)


def worker():
    launcher = Path("/mnt/app/usr/bin/toneferry")
    last = 0
    sequence = 0

    def observe(event, process, switches):
        nonlocal last, sequence
        now = time.monotonic_ns()
        if event == "progress" and now - last < INTERVAL * 10**9:
            return
        check(process.poll() is None, "player exited")
        proc = Path("/proc") / str(process.pid)
        check((proc / "exe").samefile(launcher), "player executable changed")
        # Field 22 is the process start tick. The comm field may itself contain spaces.
        ticks = int((proc / "stat").read_text().rsplit(")", 1)[1].split()[19])
        emit(event, sequence=sequence, pid=process.pid, start_ticks=ticks, switches=switches,
             monotonic_ns=now, boot_ns=time.clock_gettime_ns(time.CLOCK_BOOTTIME))
        sequence += 1
        last = now

    with TemporaryDirectory() as home:
        exercise(launcher, Path("/mnt/seek.flac"), Path(home), observe)


def validate(rows, package_sha, desktop_sha, fixture_sha):
    """Reject partial runs and stitched timelines. Window length alone never approves a release."""
    rows = iter(rows)
    header = next(rows, {})
    check(header.get("event") == "package" and header["package_sha256"] == package_sha
          and header["desktop_sha256"] == desktop_sha, "package or desktop mismatch")
    check(header.get("fixture_sha256") == fixture_sha, "fixture mismatch")
    seconds = header["seconds"]
    check(type(seconds) is int and seconds > 0, "invalid observation duration")
    first = previous = None
    for index, row in enumerate(rows):
        event = row["event"]
        check(event != "failed", "worker failed")
        check(row["sequence"] == index, "missing or repeated observation")
        if first is None:
            check(event == "start" and row["switches"] == 0, "expected one start")
            first = row
        else:
            check(event in ("progress", "end"), "interrupted run")
            check((row["pid"], row["start_ticks"]) == (first["pid"], first["start_ticks"]), "player changed")
            elapsed = row["monotonic_ns"] - previous["monotonic_ns"]
            check(0 < elapsed <= MAX_GAP * 10**9, "observation gap")
            check(abs(row["boot_ns"] - first["boot_ns"] -
                      (row["monotonic_ns"] - first["monotonic_ns"])) < 10**9, "host suspended")
            check(row["utc_ns"] >= previous["utc_ns"], "wall clock reversed")
            check(row["switches"] > previous["switches"] or
                  (event == "end" and row["switches"] == previous["switches"]), "no switch progress")
        previous = row
        if event == "end":
            break
    check(previous and previous["event"] == "end", "observation incomplete")
    duration = (previous["monotonic_ns"] - first["monotonic_ns"]) / 10**9
    check(duration >= seconds and previous["switches"] > 0, "short observation")
    # The regular media test stops the primary and checks a planned restart after the window.
    check(next(rows, {}).get("event") == "clean_exit" and not any(True for _ in rows), "unclean or extra session")
    return {"package_sha256": package_sha, "observed_seconds": duration, "switches": previous["switches"],
            "window_reached": duration >= WINDOW}


def record(base, package, desktop_sha, seconds, report):
    fixture = ROOT / "tests/fixtures/keyboard_seek.flac"
    with TemporaryDirectory() as directory:
        stage = Path(directory)
        subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)
        check(digest(stage / "usr/bin/toneferry_desktop") == desktop_sha, "wrong desktop bytes")
        command = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
                   "--ro-bind", base, "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--tmpfs", "/run",
                   "--tmpfs", "/home", "--dir", "/home/tester", "--tmpfs", "/mnt",
                   "--ro-bind", stage, "/mnt/app", "--ro-bind", fixture, "/mnt/seek.flac",
                   "--ro-bind", ROOT / "scripts/with_ci_audio.sh", "/mnt/audio"]
        for name in ("arch_stability.py", "desktop_open.py", "desktop_media.py"):
            command.extend(["--ro-bind", ROOT / "tests/e2e" / name, "/mnt/" + name])
        command.extend(["--setenv", "HOME", "/home/tester", "--setenv", "PATH", "/usr/bin",
                        "--setenv", "LANG", "C.UTF-8", "--setenv", "TONEFERRY_TEST_SOAK_SECONDS", str(seconds),
                        "--chdir", "/tmp", "--", "dbus-run-session", "--", "/mnt/audio",
                        "python3", "-B", "/mnt/arch_stability.py", "--worker"])
        with report.open("x") as stream:
            def mark(event, **fields):
                print(json.dumps(dict(event=event, utc_ns=time.time_ns(), **fields)), file=stream, flush=True)

            mark("package", package_sha256=digest(package), desktop_sha256=desktop_sha,
                 fixture_sha256=digest(fixture), seconds=seconds)
            try:
                subprocess.run(command, stdout=stream, timeout=seconds + 120, check=True)
            except BaseException as error:
                mark("failed", reason=type(error).__name__, returncode=getattr(error, "returncode", None))
                raise
            mark("clean_exit")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--arch-root", type=Path, help="start a new run instead of checking an existing report")
    parser.add_argument("--seconds", type=int)
    args = parser.parse_args()
    if bool(args.arch_root) != (args.seconds is not None) or (args.seconds is not None and args.seconds < 1):
        parser.error("provide --arch-root and positive --seconds together")
    bundle = args.download.resolve()
    subprocess.run([ROOT / "scripts/prepare_arch_download.sh", "--release", "--check", bundle], check=True)
    package, = bundle.glob("*.pkg.tar.zst")
    inventory = json.loads((bundle / "install-inventory.json").read_text())
    desktop_sha = inventory["files"]["usr/bin/toneferry_desktop"]["sha256"]
    if args.arch_root:
        record(args.arch_root.resolve(), package, desktop_sha, args.seconds, args.report)
    with args.report.open() as stream:
        print(json.dumps(validate(map(json.loads, stream), digest(package), desktop_sha,
                                  digest(ROOT / "tests/fixtures/keyboard_seek.flac"))))


if __name__ == "__main__":
    if sys.argv[1:] == ["--worker"]:
        worker()
    else:
        main()
