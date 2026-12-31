"""Reproduce an Arch BOM on its build host and reject inconsistent evidence."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
GENERATOR = ROOT / "scripts/arch_sbom.py"
sys.path.insert(0, str(GENERATOR.parent))
from arch_sbom import check_header_pin, include_directories


def verify_headers(app, components, stage):
    """A path prefix must not count as a bundled include, even if present in a macro."""
    commit = next((p["value"] for p in app.get("properties", []) if p["name"] == "toneferry:arch:commit"), None)
    for name in ("iguana", "frozen", "ormpp"):
        relative = Path("test sdk/include") / name
        folder = ROOT / relative
        for flag in ("-I", "-isystem"):
            for space in ("", " "):
                entry = {"directory": str(ROOT), "command": f'clang++ {flag}{space}"{relative}"'}
                if list(include_directories(entry)) != [folder]:
                    raise AssertionError(entry)
            entry = {"directory": str(stage), "arguments": ["clang++", flag, str(folder) + "-other",
                                                            "-DROOT=" + str(folder)]}
            if list(include_directories(entry)) != [folder.with_name(name + "-other")]:
                raise AssertionError(entry)
        if commit:
            version, = (row["version"] for row in components if row["name"] == name)
            check_header_pin(commit, name, version)
            try:
                check_header_pin(commit, name, "0" * 40)
            except ValueError as error:
                if "Header checkout differs" not in str(error):
                    raise
            else:
                raise AssertionError(f"Accepted mismatched vcpkg header version: {name}")


def verify_host_licenses(components):
    """Compare each complete license entry to the local package database, including exceptions."""
    database = Path(subprocess.check_output(["pacman-conf", "DBPath"], text=True).strip()) / "local"
    checked = set()
    for entry in components:
        if not any(prop["name"] == "toneferry:usage" for prop in entry.get("properties", [])):
            continue
        name = entry["name"]
        lines = (database / f"{name}-{entry['version']}" / "desc").read_text().splitlines()
        start = lines.index("%LICENSE%") + 1
        expected = lines[start:lines.index("", start)]
        actual = [item["license"]["name"] for item in entry["licenses"]]
        if not expected or actual != expected:
            raise AssertionError(("Host license mismatch", name, expected, actual))
        checked.add(name)
    if not {"fluent-qt", "libgcc", "qt6-base"} <= checked:
        raise AssertionError("Missing host license evidence")


def verify_release(app, metadata, host, generate):
    """Cross-check the release declarations independently of the generator."""
    info = metadata.read_text()
    prefix = "xdata = toneferry-commit="
    if "pkgname = toneferry" not in info.splitlines():
        if "properties" in app:
            raise AssertionError("Internal package must not claim a release channel")
        metadata.write_text(info + prefix + "a" * 40 + "\n")
        generate("Invalid release metadata")
        metadata.write_text(info)
        return

    packager, = (line.removeprefix("packager = ") for line in info.splitlines() if line.startswith("packager = "))
    url, = (line.removeprefix("url = ") for line in info.splitlines() if line.startswith("url = "))
    commits = [line.removeprefix(prefix) for line in info.splitlines() if line.startswith(prefix)]
    expected = None
    if url or packager != "Unknown Packager":
        expected = [{"name": "toneferry:arch:packager", "value": packager},
                    {"name": "toneferry:arch:project-url", "value": url},
                    {"name": "toneferry:arch:planned-releases", "value": url + "/releases"}]
    if commits:
        if expected is None or len(commits) != 1 or not re.fullmatch("[0-9a-f]{40}", commits[0]):
            raise AssertionError("Unexpected release commit")
        expected.append({"name": "toneferry:arch:commit", "value": commits[0]})
    if app.get("properties") != expected or "publisher" in app:
        raise AssertionError("Unexpected release declarations")

    original = host.read_text()
    host.write_text(original.replace("packager = ", "packager = Different "))
    generate("Invalid release metadata")
    host.write_text(original)
    if url:
        # Also exercise malformed and duplicate declarations on older packages without a commit.
        baseline = "".join(line for line in info.splitlines(keepends=True) if not line.startswith(prefix))
        for value in ("", "abc1234", "A" * 40, "a" * 40 + "\n" + prefix + "a" * 40):
            metadata.write_text(baseline + prefix + value + "\n")
            generate("Invalid release metadata")
        # Matching placeholders still cannot identify the packager of a new release.
        for path, text in ((host, original), (metadata, info)):
            path.write_text(text.replace(f"packager = {packager}\n", "packager = Unknown Packager\n"))
        generate("Invalid release metadata")
        host.write_text(original)
    else:
        metadata.write_text(info + prefix + "a" * 40 + "\n")
        generate("Invalid release metadata")
    metadata.write_text(info + f"packager = {packager}\n")
    generate("Invalid release metadata")
    metadata.write_text(info.replace(f"url = {url}\n", "url = https://wrong.example.invalid\n"))
    generate("Invalid release metadata")
    metadata.write_text(info)


def verify(build, bundle, stage):
    package, = bundle.glob("toneferry-*.pkg.tar.zst")
    report = stage / "runtime.txt"
    original = (bundle / "runtime.txt").read_text()
    report.write_text(original)
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)

    def generate(failure=None):
        result = subprocess.run([sys.executable, "-B", GENERATOR, "--build", build, "--package", package,
                                 "--stage", stage, "--report", report], capture_output=True, text=True, timeout=60)
        if failure:
            if not result.returncode or failure not in result.stderr:
                raise AssertionError((failure, result.returncode, result.stderr))
        elif result.returncode or result.stdout != (bundle / "sbom.cdx.json").read_text():
            raise AssertionError(result.stderr or "BOM changed on replay")

    generate()
    bom = json.loads((bundle / "sbom.cdx.json").read_text())
    verify_host_licenses(bom["components"])
    app = bom["metadata"]["component"]
    verify_headers(app, bom["components"], stage)
    if {"ref": "iguana", "dependsOn": ["frozen"]} not in bom["dependencies"]:
        raise AssertionError("Missing Iguana dependency on Frozen")
    if app["hashes"] != [{"alg": "SHA-256", "content": hashlib.sha256(package.read_bytes()).hexdigest()}]:
        raise AssertionError("Wrong package digest")
    components = {entry["bom-ref"] for entry in bom["components"]}
    targets = {target for row in bom["dependencies"] for target in row["dependsOn"]}
    if components != targets or len(components) != len(bom["components"]):
        raise AssertionError("Incomplete BOM references")
    report.write_text("".join(row for row in original.splitlines(True) if " playback:" not in row))
    generate("Incomplete runtime report")
    report.write_text(original)
    metadata = stage / ".PKGINFO"
    host = stage / ".BUILDINFO"
    verify_release(app, metadata, host, generate)
    info = metadata.read_text()
    metadata.write_text(info.replace("depend = sqlite\n", ""))
    generate("Undeclared direct dependencies")
    metadata.write_text(info)
    host.write_text(host.read_text().replace("installed = qt6-svg-", "installed = missing-"))
    generate("Host package differs from .BUILDINFO: qt6-svg")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("bundle", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        verify(args.build, args.bundle, Path(work))
