"""Replay a local Arch handoff and reject crossed reports, even with identical desktop bytes."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]


def exercise(args, work):
    report = work / "handoff.json"
    assets = work / "assets.json"
    shutil.copyfile(args.assets, assets)
    # Never copy the test profile or databases from the installation directory.
    samples = work / "samples"
    samples.mkdir()
    for path in args.installation.iterdir():
        if path.suffix in (".txt", ".json", ".runtime") and path.is_file():
            shutil.copyfile(path, samples / path.name)
    command = [sys.executable, "-B", ROOT / "scripts/arch_handoff.py", args.download, samples,
               "--assets", assets, "--commit", args.commit, "--sums-sha256", args.sums_sha256]

    def reject(reason, *extra):
        result = subprocess.run([*command, "--check", report, *extra], capture_output=True, text=True, timeout=30)
        if not result.returncode or reason not in result.stderr:
            raise AssertionError((reason, result.returncode, result.stderr))
        print("Rejected", reason)

    subprocess.run([*command, "--write", report], check=True, timeout=30)
    original = report.read_bytes()
    reject("packaging commit", "--commit", "0" * 40)
    reject("frozen one", "--sums-sha256", "0" * 64)
    reject("both the release tag", "--tag", "v0.1.1")
    for path, field, reason in ((assets, "package_sha256", "Embedded asset evidence"),
                                (samples / "acceptance.json", "package_sha256", "another package"),
                                (report, "desktop_sha256", "Handoff record mismatch")):
        saved = path.read_bytes()
        data = json.loads(saved)
        data[field] = "0" * 64
        path.write_text(json.dumps(data))
        reject(reason)
        path.write_bytes(saved)
    for name in ("fresh.json", "upgrade.txt", "rollback.runtime"):
        path = samples / name
        saved = path.read_bytes()
        path.write_bytes(saved + b" ")
        reject("Installation evidence missing or changed")
        path.write_bytes(saved)
    subprocess.run([*command, "--check", report], check=True, timeout=30)
    if report.read_bytes() != original:
        raise AssertionError("Replay modified the record")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("installation", type=Path)
    parser.add_argument("--assets", required=True, type=Path)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True)
    with TemporaryDirectory() as directory:
        exercise(parser.parse_args(), Path(directory))
