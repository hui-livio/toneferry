"""Match an Arch artifact's embedded identity to its intended distribution channel."""

import argparse
from collections import defaultdict
from pathlib import Path
import re
import subprocess
import sys


NAMES = {"toneferry", "toneferry-candidate", "toneferry-test-only"}


def verify(name, package, build):
    # Read archive metadata without running package hooks or trusting the filename.
    metadata = subprocess.check_output(["bsdtar", "-xOf", package, ".PKGINFO"], text=True)
    fields = defaultdict(list)
    for line in metadata.splitlines():
        if " = " in line:
            key, value = line.split(" = ", 1)
            fields[key].append(value)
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


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", choices=sorted(NAMES))
    parser.add_argument("package", type=Path)
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    try:
        verify(args.name, args.package, args.build)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch identity check failed: {error}")
