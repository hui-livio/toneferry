"""Replay a local Arch handoff and reject crossed reports, even with identical desktop bytes."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]


def reject_rebuild_changes(command, rebuild, output):
    """A modified rebuild must fail initial validation, before any handoff exists."""
    original = rebuild.read_bytes()
    data = json.loads(original)
    field = "submodules" if "submodules" in data else "vcpkg_headers"
    installed = data["installed"]
    inputs = data["link_inputs"]
    desktop = "usr/bin/toneferry_desktop"
    changes = (
        ("commit", "0" * 40),
        ("source_date_epoch", data["source_date_epoch"] + 1),
        (field, {**data[field], "iguana": "0" * 40}),
        ("package_sha256", "0" * 64),
        ("sha256sums_sha256", "0" * 64),
        ("installed", {**installed, desktop: {**installed[desktop], "sha256": "0" * 64}}),
        ("link_inputs", {**inputs, "inputs/libFluentQt.a": "0" * 64}),
        ("installed", {name: item for name, item in installed.items() if name != "usr/bin/toneferry-db"}),
        ("link_inputs", {**inputs, "inputs/extra.o": "0" * 64}),
    )
    for field, value in changes:
        if value == data[field]:
            raise AssertionError(f"Expected a different rebuild field: {field}")
        rebuild.write_text(json.dumps({**data, field: value}))
        result = subprocess.run([*command, "--write", output], capture_output=True, text=True, timeout=30)
        if not result.returncode or "Rebuild evidence mismatch" not in result.stderr or output.exists():
            raise AssertionError((field, result.returncode, result.stderr))
        print("Rejected rebuild", field)
    rebuild.write_bytes(original)


def reject_incomplete_phases(command, samples, output):
    """D-032: reject a truncated snapshot before the first handoff record is written."""
    acceptance = samples / "acceptance.json"
    original = acceptance.read_bytes()
    for run in ("fresh", "baseline", "upgrade", "rollback", "retry"):
        path = samples / f"{run}.json"
        saved = path.read_bytes()
        inventory = set(path.with_suffix(".txt").read_text().splitlines())
        for phase in ("startup", "playing", "paused_seek", "track_change", "stopped", "restart"):
            data = json.loads(saved)
            phases = data["phases"]
            # Retain any names unique to this phase so the text inventory still matches.
            others = set().union(*(names for key, names in phases.items() if key != phase))
            names = phases[phase]
            phases[phase] = [name for name in names if name.startswith("libQt6Core.so") or name not in others]
            if names == phases[phase] or others.union(phases[phase]) != inventory:
                raise AssertionError(("Expected a truncated phase with unchanged library union", run, phase))
            path.write_text(json.dumps(data))
            evidence = json.loads(original)
            evidence["files"][path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
            acceptance.write_text(json.dumps(evidence))
            result = subprocess.run([*command, "--write", output], capture_output=True, text=True, timeout=30)
            reason = f"Invalid library inventory for {phase}"
            if not result.returncode or reason not in result.stderr or output.exists():
                raise AssertionError((run, phase, result.returncode, result.stderr))
            print("Rejected", run, phase)
        path.write_bytes(saved)
    acceptance.write_bytes(original)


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
    base = [sys.executable, "-B", ROOT / "scripts/arch_handoff.py", args.download, samples,
            "--assets", assets, "--commit", args.commit, "--sums-sha256", args.sums_sha256]
    previous = ["--previous-download", args.previous_download]
    replay_only = base.copy()
    if args.rebuild:
        rebuild = work / "rebuild.json"
        shutil.copyfile(args.rebuild, rebuild)
        replay_only.extend(["--rebuild", rebuild])
    incomplete = work / "incomplete.json"
    result = subprocess.run([*replay_only, "--write", incomplete], capture_output=True, text=True, timeout=30)
    if not result.returncode or "--write requires --previous-download" not in result.stderr or incomplete.exists():
        raise AssertionError("Accepted a new handoff without verifying the old package")
    command = [*replay_only, *previous]

    def reject(reason, *extra):
        result = subprocess.run([*command, "--check", report, *extra], capture_output=True, text=True, timeout=30)
        if not result.returncode or reason not in result.stderr:
            raise AssertionError((reason, result.returncode, result.stderr))
        print("Rejected", reason)

    subprocess.run([*command, "--write", report], check=True, timeout=30)
    original = report.read_bytes()
    if args.rebuild:
        if json.loads(original).get("rebuild_sha256") != hashlib.sha256(args.rebuild.read_bytes()).hexdigest():
            raise AssertionError("Handoff does not bind the original rebuild report")
        reject_rebuild_changes(command, rebuild, incomplete)
        result = subprocess.run([*base, *previous, "--check", report], capture_output=True, text=True, timeout=30)
        if not result.returncode or "Handoff record mismatch" not in result.stderr:
            raise AssertionError("Accepted a missing rebuild report")
        print("Rejected missing rebuild report")
        saved = rebuild.read_bytes()
        rebuild.write_bytes(saved + b" ")
        reject("Handoff record mismatch")
        rebuild.write_bytes(saved)
    elif "rebuild_sha256" in json.loads(original):
        raise AssertionError("Unexpected rebuild digest on a legacy handoff")
    reject("packaging commit", "--commit", "0" * 40)
    reject("frozen one", "--sums-sha256", "0" * 64)
    reject("both the release tag", "--tag", "v0.1.1")
    acceptance = samples / "acceptance.json"
    saved = acceptance.read_bytes()
    data = json.loads(saved)
    data["previous_package_sha256"] = "f" * 64
    acceptance.write_text(json.dumps(data))
    result = subprocess.run([*command, "--write", incomplete], capture_output=True, text=True, timeout=30)
    if not result.returncode or "Previous package digest mismatch" not in result.stderr or incomplete.exists():
        raise AssertionError("Accepted a mismatched previous package digest")
    acceptance.write_bytes(saved)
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
    reject_incomplete_phases(command, samples, incomplete)
    subprocess.run([*replay_only, "--check", report], check=True, timeout=30)
    subprocess.run([*command, "--check", report], check=True, timeout=30)
    if report.read_bytes() != original:
        raise AssertionError("Replay modified the record")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("installation", type=Path)
    parser.add_argument("--previous-download", type=Path, required=True)
    parser.add_argument("--rebuild", type=Path)
    parser.add_argument("--assets", required=True, type=Path)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True)
    with TemporaryDirectory() as directory:
        exercise(parser.parse_args(), Path(directory))
