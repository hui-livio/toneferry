"""Match an Arch artifact's embedded identity to its intended distribution channel."""

import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
NAMES = {"toneferry", "toneferry-candidate", "toneferry-test-only"}
PROJECT_URL = "https://github.com/hui-livio/toneferry"


def read_fields(package, member):
    """Preserve duplicate fields so a later declaration cannot hide the first one."""
    metadata = subprocess.check_output(["bsdtar", "-xOf", package, member], text=True)
    fields = defaultdict(list)
    for line in metadata.splitlines():
        if " = " in line:
            key, value = line.split(" = ", 1)
            fields[key].append(value)
    return fields


def release_packager(info, build_info):
    """Return the declared packager, or None for the original metadata-free releases."""
    packagers = info.get("packager", [])
    if len(packagers) != 1 or packagers != build_info.get("packager"):
        raise ValueError("Invalid release metadata: expected matching packager in .PKGINFO and .BUILDINFO")
    packager, = packagers
    if info.get("url") == [""] and packager == "Unknown Packager":
        return None
    if info.get("url") != [PROJECT_URL]:
        raise ValueError("Invalid release metadata: expected the ToneFerry project URL")
    if (not packager.isprintable() or packager != packager.strip()
            or not re.fullmatch(r"[^<>]+ <[^<>@\s]+@[^<>@\s]+>", packager)):
        raise ValueError("Invalid release metadata: configure PACKAGER as 'Name <email>' for public distribution")
    return packager


def release_commit(info):
    """Read the packaging checkout declaration. Older downloads have no commit field."""
    values = [field for field in info.get("xdata", []) if field.partition("=")[0] == "toneferry-commit"]
    if not values:
        return None
    if len(values) != 1 or not re.fullmatch(r"toneferry-commit=[0-9a-f]{40}", values[0]):
        raise ValueError("Invalid release metadata: expected one full packaging commit")
    return values[0].split("=", 1)[1]


def release_properties(packager, commit=None):
    """Separate makepkg's declaration and the intended channel from verified publisher identity."""
    properties = [{"name": "toneferry:arch:packager", "value": packager},
                  {"name": "toneferry:arch:project-url", "value": PROJECT_URL},
                  {"name": "toneferry:arch:planned-releases", "value": PROJECT_URL + "/releases"}]
    if commit:
        properties.append({"name": "toneferry:arch:commit", "value": commit})
    return properties


def check_sbom(package, sbom, name, version, packager, commit=None):
    app = json.loads(sbom.read_text())["metadata"]["component"]
    with package.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if (app["name"] != name or app["version"] != version
            or app["hashes"] != [{"alg": "SHA-256", "content": digest}]):
        raise ValueError("SBOM differs from the package")
    expected = release_properties(packager, commit) if packager else None
    if app.get("properties") != expected or "publisher" in app:
        raise ValueError("SBOM differs from the release metadata")


def check_release_build(cache, build, commit):
    """Reject stale checkout and cache declarations when producing new release artifacts."""
    for key, expected in (("CMAKE_HOME_DIRECTORY", ROOT), ("CMAKE_CACHEFILE_DIR", build.resolve())):
        prefix = key + ":INTERNAL="
        values = [Path(line.removeprefix(prefix)) for line in cache if line.startswith(prefix)]
        if len(values) != 1 or not values[0].is_absolute() or values[0].resolve() != expected:
            raise ValueError(f"Release build mismatch: {key}")
    head = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "--verify", "HEAD"], text=True).strip()
    if not commit or commit != head:
        raise ValueError("Packaging commit missing or different from checkout HEAD")


def verify(name, package, build, sbom=None):
    # Read archive metadata without running package hooks or trusting the filename.
    fields = read_fields(package, ".PKGINFO")
    version, = fields["pkgver"]
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+-1", version):
        raise ValueError("Unexpected package version")
    if build:
        cache = (build / "CMakeCache.txt").read_text().splitlines()
        if f"CMAKE_PROJECT_VERSION:STATIC={version[:-2]}" not in cache:
            raise ValueError("Package version differs from the build")
        if name == "toneferry":
            required = {"CMAKE_BUILD_TYPE:STRING=Release", "TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON"}
            if not required.issubset(cache):
                raise ValueError("Expected official Release build")
    if fields["pkgname"] != [name] or fields["pkgbase"] != [name]:
        raise ValueError("Wrong package identity")
    if fields["arch"] != ["x86_64"] or package.name != f"{name}-{version}-x86_64.pkg.tar.zst":
        raise ValueError("Unexpected package filename or architecture")
    if set(fields["conflict"]) != NAMES - {name}:
        raise ValueError("Wrong package conflicts")
    description, = fields["pkgdesc"]
    if ("DO NOT DISTRIBUTE" in description) != (name != "toneferry"):
        raise ValueError("Wrong distribution marker")
    packager = None
    commit = release_commit(fields)
    if commit and name != "toneferry":
        raise ValueError("Invalid release metadata: unexpected release commit on internal channel")
    if name == "toneferry":
        packager = release_packager(fields, read_fields(package, ".BUILDINFO"))
        if packager is None:
            if build or commit:
                raise ValueError("Invalid release metadata: historical package is for replay only")
            print("Historical package without release metadata: offline replay only", file=sys.stderr)
        if build:
            check_release_build(cache, build, commit)
    if sbom:
        check_sbom(package, sbom, name, version, packager, commit)
    return commit


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", choices=sorted(NAMES))
    parser.add_argument("package", type=Path)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--sbom", type=Path)
    parser.add_argument("--commit", help="require the exact packaging checkout")
    args = parser.parse_args()
    try:
        actual = verify(args.name, args.package, args.build, args.sbom)
        if args.commit is not None and args.commit != actual:
            raise ValueError("Packaging commit mismatch")
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch identity check failed: {error}")
