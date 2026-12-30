"""Verify an Arch download and run desktop interactions in independent, private sessions."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from arch_rebuild_evidence import verify_download
from check_arch_package import read_fields, release_commit
from check_ffmpeg_relink import digest
from check_release_assets import install_inventory


def trial(base, stage, tone, scenario, mode, result):
    result.mkdir()
    command = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
               "--ro-bind", base, "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp",
               "--tmpfs", "/run", "--tmpfs", "/home", "--dir", "/home/tester", "--tmpfs", "/mnt",
               "--ro-bind", stage, "/mnt/app", "--ro-bind", tone, "/mnt/tone.flac",
               "--ro-bind", ROOT / "scripts/with_ci_audio.sh", "/mnt/audio", "--bind", result, "/mnt/out",
               "--setenv", "HOME", "/home/tester", "--setenv", "PATH", "/usr/bin", "--setenv", "LANG", "C.UTF-8",
               "--setenv", "QT_QPA_PLATFORM", "xcb", "--setenv", "QT_STYLE_OVERRIDE", "Fusion",
               "--setenv", "QT_LINUX_ACCESSIBILITY_ALWAYS_ON", "1"]
    driver = f"desktop_{scenario}.py"
    for module in ("desktop_open.py", "desktop_media.py", "arch_first_pcm.py", "desktop_ui.py", driver):
        command.extend(["--ro-bind", ROOT / "tests/e2e" / module, "/mnt/" + module])
    if scenario == "keyboard":
        command.extend(["--ro-bind", ROOT / "tests/e2e/desktop_output.py", "/mnt/desktop_output.py"])
    if scenario in ("output", "keyboard"):
        command.extend(["--ro-bind", ROOT / "scripts/check_pipewire_route.py", "/mnt/check_pipewire_route.py"])
    command.extend(["--chdir", "/tmp", "--", "xvfb-run", "-a", "-s", "-screen 0 1440x960x24 -nolisten tcp",
                    "dbus-run-session", "--", "/mnt/audio", "--pcm-fifo", "python3", "-B",
                    "/mnt/" + driver, mode])
    subprocess.run(command, check=True, timeout=75, stdout=sys.stderr)
    return json.loads((result / "result.json").read_text())


def run(args, work, scenario, modes):
    bundle = args.download.resolve()
    verify_download(bundle, args.sums_sha256)
    source, = bundle.glob("*.pkg.tar.zst")
    package = work / source.name
    shutil.copyfile(source, package)
    package_sha = digest(package)
    sums = (bundle / "SHA256SUMS").read_bytes()
    if (hashlib.sha256(sums).hexdigest() != args.sums_sha256
            or f"{package_sha}  {source.name}" not in sums.decode().splitlines()):
        raise ValueError("Unexpected archive digest")
    if release_commit(read_fields(package, ".PKGINFO")) != args.commit:
        raise ValueError("Packaging commit mismatch")
    stage = work / "stage"
    stage.mkdir()
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)
    pin = (ROOT / "keys/official-plugin.pub").read_text().strip()
    inventory = install_inventory(stage, pin, False)
    if inventory != json.loads((bundle / "install-inventory.json").read_text()):
        raise ValueError("Unexpected package contents")
    tone = work / "tone.flac"
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                    "sine=frequency=440:sample_rate=48000:duration=30", "-ac", "2",
                    "-sample_fmt", "s16", "-c:a", "flac", tone], check=True)
    trials = {mode: trial(args.arch_root.resolve(), stage, tone, scenario, mode, work / mode) for mode in modes}
    verify_download(bundle, args.sums_sha256)
    return {"packaging_commit": args.commit, "sha256sums_sha256": args.sums_sha256, "package_sha256": package_sha,
            "desktop_sha256": inventory["files"]["usr/bin/toneferry_desktop"]["sha256"],
            "fixture_sha256": digest(tone), "trials": trials}


def main(description, scenario, modes):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("arch_root", type=Path)
    parser.add_argument("download", type=Path)
    parser.add_argument("output", type=Path, help="new JSON evidence file")
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error("expected a new evidence file")
    with TemporaryDirectory() as directory:
        report = run(args, Path(directory), scenario, modes)
    with args.output.open("x") as stream:
        print(json.dumps(report, indent=2, sort_keys=True), file=stream)
    return report
