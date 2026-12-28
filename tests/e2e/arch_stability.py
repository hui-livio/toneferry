"""Record and verify one continuous offline media-control run on a trusted Arch package."""

import argparse
import hashlib
import json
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


def check_sample(row, first, previous):
    """Apply the same continuity rules during recording and replay."""
    check(row["event"] != "failed", "worker failed")
    for key in ("sequence", "pid", "start_ticks", "switches", "monotonic_ns", "boot_ns", "utc_ns"):
        value = row.get(key)
        check(type(value) is int and value >= 0, f"invalid {key}")
    check(row["pid"] > 0, "invalid pid")
    if previous is None:
        check(row["event"] == "start" and row["sequence"] == row["switches"] == 0, "expected one start")
        return
    check(row["event"] in ("progress", "end"), "interrupted run")
    check(row["sequence"] == previous["sequence"] + 1, "missing or repeated observation")
    check((row["pid"], row["start_ticks"]) == (first["pid"], first["start_ticks"]), "player changed")
    elapsed = row["monotonic_ns"] - previous["monotonic_ns"]
    check(0 < elapsed <= MAX_GAP * 10**9, "observation gap")
    check(abs(row["boot_ns"] - first["boot_ns"] -
              (row["monotonic_ns"] - first["monotonic_ns"])) < 10**9, "host suspended")
    check(row["utc_ns"] >= previous["utc_ns"], "wall clock reversed")
    check(row["switches"] > previous["switches"] or
          (row["event"] == "end" and row["switches"] == previous["switches"]), "no switch progress")


def worker():
    launcher = Path("/mnt/app/usr/bin/toneferry")
    first = previous = None

    def observe(event, process, switches):
        nonlocal first, previous
        now = time.monotonic_ns()
        if previous and event == "progress" and now - previous["monotonic_ns"] < INTERVAL * 10**9:
            return
        check(process.poll() is None, "player exited")
        proc = Path("/proc") / str(process.pid)
        check((proc / "exe").samefile(launcher), "player executable changed")
        # Field 22 is the process start tick. The comm field may itself contain spaces.
        ticks = int((proc / "stat").read_text().rsplit(")", 1)[1].split()[19])
        row = dict(event=event, sequence=previous["sequence"] + 1 if previous else 0,
                   pid=process.pid, start_ticks=ticks, switches=switches, utc_ns=time.time_ns(),
                   monotonic_ns=now, boot_ns=time.clock_gettime_ns(time.CLOCK_BOOTTIME))
        # Keep the offending sample as evidence even when the run stops early.
        print(json.dumps(row), flush=True)
        check_sample(row, first, previous)
        if first is None:
            first = row
        previous = row

    with TemporaryDirectory() as home:
        exercise(launcher, Path("/mnt/seek.flac"), Path(home), observe)


def validate(rows, package_sha, desktop_sha, fixture_sha, *, status=False):
    """Only a clean, complete run may reach the window, including in read-only status mode."""
    rows = iter(rows)
    header = next(rows, {})
    check(header.get("event") == "package" and header["package_sha256"] == package_sha
          and header["desktop_sha256"] == desktop_sha, "package or desktop mismatch")
    check(header.get("fixture_sha256") == fixture_sha, "fixture mismatch")
    seconds = header["seconds"]
    check(type(seconds) is int and seconds > 0, "invalid observation duration")
    first = previous = None
    for row in rows:
        check_sample(row, first, previous)
        if first is None:
            first = row
        previous = row
        if row["event"] == "end":
            break

    duration = (previous["monotonic_ns"] - first["monotonic_ns"]) / 10**9 if first else 0
    switches = previous["switches"] if previous else 0
    phase = "observing" if first else "starting"
    if previous and previous["event"] == "end":
        check(duration >= seconds and switches > 0, "short observation")
        # The regular media test checks a planned restart after the observation.
        phase = "finishing"
        for exit_row in rows:
            check(phase == "finishing" and isinstance(exit_row, dict) and exit_row.get("event") == "clean_exit",
                  "unclean or extra session")
            phase = "complete"

    result = {"package_sha256": package_sha, "observed_seconds": duration, "switches": switches,
              "window_reached": phase == "complete" and duration >= WINDOW}
    if status:
        result.update(status=phase, requested_seconds=seconds)
        if phase != "complete":
            # Freshness is a diagnostic only. UTC must never contribute to the measured duration.
            age = time.time_ns() - (previous or header)["utc_ns"]
            check(0 <= age <= MAX_GAP * 10**9, "stale observation or clock mismatch")
            result["age_seconds"] = age / 10**9
    else:
        check(phase == "complete", "observation incomplete")
    return result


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
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--status", action="store_true", help="inspect a recent partial or completed report")
    mode.add_argument("--arch-root", type=Path, help="start a new run instead of checking an existing report")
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
                                  digest(ROOT / "tests/fixtures/keyboard_seek.flac"), status=args.status)))


if __name__ == "__main__":
    if sys.argv[1:] == ["--worker"]:
        worker()
    else:
        main()
