"""D-032: inspect installed Arch x86_64 executables, plus optional live playback evidence."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

PROGRAMS = ("toneferry_desktop", "toneferry_quickjs_startup_worker", "toneferry-db")
FORBIDDEN = re.compile(r"lib(?:Qt[56]Network|node|bun)\.so(?:\.|$)")


def inspect(binary):
    env = {"PATH": os.defpath, "LC_ALL": "C"}
    header = subprocess.check_output(["readelf", "-d", binary], env=env, text=True)
    direct = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", header))
    # Query the system loader, not an interpreter chosen by the executable.
    listing = subprocess.check_output(["/usr/lib/ld-linux-x86-64.so.2", "--list", binary], env=env, text=True)
    resolved = set(re.findall(r"^\s*(\S+) => /", listing, re.M))
    if not direct or not direct <= resolved:
        raise ValueError(f"Incomplete runtime inventory for {binary.name}: {direct - resolved}")
    return direct, resolved - direct


def audit(bindir, playback, report_only):
    blocked = False
    for name in PROGRAMS:
        direct, indirect = inspect(bindir / name)
        groups = {"direct": direct, "transitive": indirect}
        if playback and name == "toneferry_desktop":
            loaded = set(playback.read_text().splitlines())
            if not loaded or not any(lib.startswith("libQt6Core.so") for lib in loaded):
                raise ValueError("Missing live desktop evidence")
            groups["playback"] = loaded
        for group, libraries in groups.items():
            print(f"{name} {group}: {' '.join(sorted(libraries))}")
            for lib in sorted(libraries):
                if FORBIDDEN.match(lib):
                    # Only the already documented desktop Qt Multimedia dependency
                    # is provisional in development. Direct dependencies always fail.
                    known = (name == "toneferry_desktop" and group != "direct"
                             and "libQt6Multimedia.so.6" in direct
                             and "libQt6Network.so.6" in indirect
                             and re.fullmatch(r"libQt6Network\.so\.6(?:\.\d+)*", lib) is not None)
                    warn = report_only and known
                    blocked |= not warn
                    level = "warning" if warn else "error"
                    print(f"::{level}::D-032 {name} {group}: {lib}")
    return int(blocked)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bindir", type=Path)
    parser.add_argument("--playback", type=Path)
    parser.add_argument("--allow-known-qt-network", action="store_true")
    args = parser.parse_args()
    sys.exit(audit(args.bindir, args.playback, args.allow_known_qt_network))
