"""Audit Qt resources in a trusted Arch release against its relink objects and attribution files."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import check_release_assets as assets

OBJECTS = {
    "libFluentQt.a": "qrc_resources.cpp.o",
    "libtoneferry_desktop_local_playback.a": "qrc_toneferry_desktop_design.cpp.o",
}
FACES = {
    ":/res/fonts/FluentQtUIText-Regular.ttf": ("FluentQt UI Text", "Regular"),
    ":/res/fonts/FluentQtUIText-Semibold.ttf": ("FluentQt UI Text", "Semibold"),
    ":/res/fonts/FluentQtUIDisplay-Semibold.ttf": ("FluentQt UI Display", "Semibold"),
    ":/res/fonts/FluentQtUIHeading-Semibold.ttf": ("FluentQt UI Heading", "Semibold"),
    ":/res/icons/FluentQtIcons.ttf": ("FluentQt Icons", "Regular"),
}
CATALOGS = {":/res/icons/FluentQtIcons.json", ":/res/icons/FluentQtIconAliases.json"}


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def probe(work, desktop, manifest):
    # A name in a string literal or a QRC input does not establish inclusion in the installed ELF.
    binary = desktop.read_bytes()
    sections = {}
    for archive, member in OBJECTS.items():
        library = work / "relink/inputs" / archive
        if sha256(library) != manifest["files"]["inputs/" + archive]:
            raise ValueError(f"Relink input mismatch: {archive}")
        obj = work / member
        obj.write_bytes(subprocess.check_output(["ar", "p", library, member], timeout=15))
        raw = work / (member + ".rodata")
        subprocess.run(["objcopy", "--dump-section", f".rodata={raw}", obj, work / "copy.o"], check=True)
        section = raw.read_bytes()
        if not section or section not in binary:
            raise ValueError(f"Resource section missing from desktop: {member}")
        sections[member] = sha256(raw)

    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "Qt6Gui"], text=True)
    executable = work / "probe"
    subprocess.run(["clang++", "-std=c++23", "-fPIC", "-Wall", "-Wextra", "-Werror",
                    Path(__file__).with_suffix(".cpp"), *(work / name for name in OBJECTS.values()),
                    *shlex.split(flags), "-o", executable], check=True, timeout=90)
    output = subprocess.check_output([
        "bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
        "--ro-bind", "/usr", "/usr", "--symlink", "/usr/lib", "/lib64", "--symlink", "/usr/lib", "/lib",
        "--ro-bind", "/etc/fonts", "/etc/fonts", "--dev", "/dev", "--proc", "/proc",
        "--tmpfs", "/tmp", "--ro-bind", executable, "/probe",
        "--setenv", "HOME", "/tmp", "--setenv", "QT_QPA_PLATFORM", "offscreen", "--chdir", "/tmp", "/probe"
    ], timeout=30)
    return sections, json.loads(output)


def check_resources(resources, sources):
    owned = {":/toneferry/" + name: sources[source] for name, source in assets.EMBEDDED.items()}
    expected = set(owned) | set(FACES) | CATALOGS
    if set(resources) != expected:
        raise ValueError(f"Resource inventory changed: {sorted(set(resources) ^ expected)}")
    for name, digest in owned.items():
        if resources[name]["sha256"] != digest:
            raise ValueError(f"Embedded digest mismatch: {name}")
    for name, identity in FACES.items():
        if (resources[name]["family"], resources[name]["style"]) != identity:
            raise ValueError(f"Unexpected font identity: {name}")


def check_attribution(bom, notices):
    components = {item["bom-ref"]: item for item in bom["components"]}
    dependencies = {item["ref"]: item["dependsOn"] for item in bom["dependencies"]}
    attribution = (notices / "FluentQt/THIRD_PARTY_NOTICES.md").read_text()
    for name, license_name in (("Inter", "OFL-1.1"), ("Fluent UI System Icons", "MIT")):
        item = components.get(name, {})
        version = re.search(re.escape(name) + r" (\d+(?:\.\d+)+)", attribution)
        if (item.get("name") != name or name not in dependencies.get("fluent-qt", [])
                or not version or item.get("version") != version[1]
                or item.get("licenses") != [{"license": {"name": license_name}}]):
            raise ValueError(f"Inconsistent SBOM attribution: {name}")


def check_relink_notices(notices, kit, manifest):
    for name in assets.RELINK_NOTICES:
        expected = manifest["files"].get("licenses/" + name)
        archived = kit / "licenses" / name
        if (not archived.is_file() or archived.is_symlink() or not archived.resolve().is_relative_to(kit.resolve())
                or sha256(notices / name) != expected or sha256(archived) != expected):
            raise ValueError(f"Relink notice mismatch: {name}")


def exercise(bundle, work, prefix):
    subprocess.run([ROOT / "scripts/prepare_arch_download.sh", "--release", "--check", bundle], check=True)
    package, = bundle.glob("*.pkg.tar.zst")
    subprocess.run(["bsdtar", "-xf", package, "-C", work], check=True)
    subprocess.run(["tar", "-xf", bundle / "relink.tar", "-C", work, "relink/relink.json", "relink/licenses",
                    *("relink/inputs/" + name for name in OBJECTS)], check=True)
    manifest = json.loads((work / "relink/relink.json").read_text())
    desktop = work / "usr/bin/toneferry_desktop"
    inventory = json.loads((bundle / "install-inventory.json").read_text())
    desktop_sha = sha256(desktop)
    expected_desktop = inventory["files"]["usr/bin/toneferry_desktop"]["sha256"]
    if desktop_sha != manifest["installed_sha256"] or desktop_sha != expected_desktop:
        raise ValueError("Desktop identity mismatch")
    if sha256(work / "relink/inputs/libFluentQt.a") != sha256(Path("/usr/lib/libFluentQt.a")):
        raise ValueError("FluentQt SDK differs from the relink input")
    assets.check_sources(ROOT)
    assets.check_stage(ROOT, work, Path("/usr/share/licenses/FluentQt"), prefix)
    notices = work / "usr/share/licenses/toneferry"
    check_relink_notices(notices, work / "relink", manifest)
    bom = json.loads((bundle / "sbom.cdx.json").read_text())
    package_sha = sha256(package)
    if bom["metadata"]["component"]["hashes"] != [{"alg": "SHA-256", "content": package_sha}]:
        raise ValueError("SBOM package mismatch")
    check_attribution(bom, notices)
    sections, resources = probe(work, desktop, manifest)
    sources = {item["path"]: item["sha256"] for item in json.loads((notices / "release_assets.json").read_text())}
    check_resources(resources, sources)
    return {"package_sha256": package_sha, "desktop_sha256": desktop_sha,
            "section_sha256": sections, "resources": resources}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("--vcpkg-prefix", type=Path, default=assets.vcpkg_prefix(None))
    args = parser.parse_args()
    with TemporaryDirectory() as directory:
        print(json.dumps(exercise(args.download.resolve(), Path(directory), args.vcpkg_prefix), sort_keys=True, indent=2))
