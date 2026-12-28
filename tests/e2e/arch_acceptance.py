"""Run official-release CTest with a private extraction of one trusted Arch package per install case."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]
from arch_rebuild_evidence import verify_download
from check_arch_package import read_fields, release_commit
from check_ci_report import ARCH_PACKAGE_CASES, REQUIRED, verify
from check_ffmpeg_relink import digest
from check_release_assets import install_inventory


def check_build(build, bundle, package, stage):
    """Check the companion build against the archive before starting any test cases."""
    cache = set((build / "CMakeCache.txt").read_text().splitlines())
    required = {"CMAKE_BUILD_TYPE:STRING=Release", "TONEFERRY_BUILD_TESTS:BOOL=ON",
                "TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE:BOOL=ON", "TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON",
                "TONEFERRY_DESKTOP_PIPEWIRE:BOOL=ON"}
    pin = (ROOT / "keys/official-plugin.pub").read_text().strip()
    required.add("TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY:STRING=" + pin)
    if required - cache:
        raise ValueError("Expected an official Release test build with strict offline acceptance")
    expected = json.loads((bundle / "install-inventory.json").read_text())
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)
    if install_inventory(stage, pin, False) != expected:
        raise ValueError("Unexpected package contents")
    # Only this comparison uses cmake --install. The tests themselves unpack the archive.
    with TemporaryDirectory() as directory:
        subprocess.run(["cmake", "--install", build, "--prefix", "/usr", "--component", "ToneFerryDesktop"],
                       check=True, env={**os.environ, "DESTDIR": directory}, stdout=sys.stderr)
        if install_inventory(Path(directory), pin, False) != expected:
            raise ValueError("Test build installation differs from the selected package")
    return expected["files"]["usr/bin/toneferry_desktop"]["sha256"]


def run(args, stage):
    bundle, build, output = args.download.resolve(), args.build.resolve(), args.output.resolve()
    verify_download(bundle, args.sums_sha256)
    package, = bundle.glob("*.pkg.tar.zst")
    package_sha = digest(package)
    if release_commit(read_fields(package, ".PKGINFO")) != args.commit:
        raise ValueError("Packaging commit mismatch")
    desktop = check_build(build, bundle, package, stage)
    output.mkdir()
    junit = output / "ctest.xml"
    playback = output / "playback.txt"
    env = dict(os.environ, TONEFERRY_TEST_ARCH_PACKAGE=str(package), TONEFERRY_TEST_ARCH_SHA256=package_sha,
               TONEFERRY_CI_PLAYBACK_LIBRARIES=str(playback))
    subprocess.run(["dbus-run-session", "--", ROOT / "scripts/with_ci_audio.sh", "ctest", "--test-dir", build,
                    "--no-tests=error", "--output-on-failure", "--parallel", "2", "--output-junit", junit],
                   check=True, env=env, stdout=sys.stderr)
    suite = ET.parse(junit)
    verify(suite, "arch-release", package_sha=package_sha)
    subprocess.run([sys.executable, "-B", ROOT / "tools/check_runtime_dependencies.py", stage / "usr/bin",
                    "--playback", playback, "--require-phases", "--local-only"], check=True, stdout=sys.stderr)
    verify_download(bundle, args.sums_sha256)
    # Record scopes separately. The component tests also exercise test-signed fixtures.
    summary = {"package_sha256": package_sha, "desktop_sha256": desktop, "packaging_commit": args.commit,
               "sha256sums_sha256": args.sums_sha256, "tests_passed": len(list(suite.iter("testcase"))),
               "archive_cases": sorted(ARCH_PACKAGE_CASES),
               "required_build_cases": sorted(REQUIRED["arch-release"] - ARCH_PACKAGE_CASES),
               "reports": {path.name: digest(path) for path in (junit, playback, playback.with_suffix(".json"))}}
    with (output / "checkpoints.json").open("x") as stream:
        print(json.dumps(summary, sort_keys=True, indent=2), file=stream)
    print(f"{summary['tests_passed']} tests passed, {len(ARCH_PACKAGE_CASES)} used the selected archive")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path, help="new local evidence directory")
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True)
    try:
        with TemporaryDirectory() as work:
            run(parser.parse_args(), Path(work))
    except (OSError, ValueError, KeyError, ET.ParseError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch acceptance failed: {error}")
