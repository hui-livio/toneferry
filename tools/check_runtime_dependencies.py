"""D-032: inspect installed Arch x86_64 executables, plus optional live playback evidence."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

PROGRAMS = ("toneferry_desktop", "toneferry_quickjs_startup_worker", "toneferry-db")
FORBIDDEN = re.compile(r"lib(?:Qt[56]Network|node|bun)\.so(?:\.|$)")


# Include protocol libraries pulled in by a distribution build of libavformat.
NETWORK = re.compile(r"lib(?:curl|ssh2?|ssl|gnutls|srt|zmq|nghttp[23]|ngtcp2(?:_crypto_\w+)?|"
                     r"rist|rtmp|smbclient|soup-[0-9.]+|quiche|Qt[56]WebSockets)\.so(?:\.|$)")


def direct_dependencies(binary):
    """Read the sampled ELF without resolving it against the replay host's libraries."""
    header = subprocess.check_output(["readelf", "-d", binary], env={"PATH": os.defpath, "LC_ALL": "C"}, text=True)
    direct = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", header))
    if not direct:
        raise ValueError(f"Missing direct dependencies for {binary.name}")
    return direct


def inspect(binary):
    env = {"PATH": os.defpath, "LC_ALL": "C"}
    direct = direct_dependencies(binary)
    # Query the system loader, not an interpreter chosen by the executable.
    listing = subprocess.check_output(["/usr/lib/ld-linux-x86-64.so.2", "--list", binary], env=env, text=True)
    resolved = set(re.findall(r"^\s*(\S+) => /", listing, re.M))
    if not direct <= resolved:
        raise ValueError(f"Incomplete runtime inventory for {binary.name}: {direct - resolved}")
    return direct, resolved - direct


def mapped_library(soname):
    # /proc maps the real filename. Arch SQLite uses the product version instead of the ABI suffix.
    if soname == "libsqlite3.so.0":
        return re.compile(r"libsqlite3\.so\.(?:0(?:\.[0-9]+)*|3\.[0-9]+\.[0-9]+)")
    return re.compile(re.escape(soname) + r"(?:\.[0-9]+)*")


def check_samples(phases, playback, direct):
    """Require the persistent dependencies in each sample, allowing optional plugins to vary."""
    if not isinstance(phases, dict) or set(phases) != {
            "startup", "playing", "paused_seek", "track_change", "stopped", "restart"}:
        raise ValueError("Incomplete playback phases")
    required = {lib: mapped_library(lib) for lib in direct | {"libQt6Core.so.6"}}
    combined = set()
    for phase, names in phases.items():
        if (not isinstance(names, list) or not all(isinstance(name, str) and name and Path(name).name == name
                                                   for name in names) or len(names) != len(set(names))):
            raise ValueError(f"Invalid library inventory for {phase}")
        missing = sorted(lib for lib, pattern in required.items() if not any(map(pattern.fullmatch, names)))
        if missing:
            raise ValueError(f"Invalid library inventory for {phase}: missing {', '.join(missing)}")
        combined.update(names)
    if combined != set(playback.read_text().splitlines()):
        raise ValueError("Playback library inventory differs from phase evidence")


def check_phases(binary, playback):
    evidence = json.loads(playback.with_suffix(".json").read_text())
    with binary.open("rb") as stream:
        checksum = hashlib.file_digest(stream, "sha256").hexdigest()
    if evidence["desktop_sha256"] != checksum:
        raise ValueError("Playback evidence belongs to a different desktop")
    check_samples(evidence["phases"], playback, direct_dependencies(binary))


def audit(bindir, playback, report_only, local_only=False):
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
                if FORBIDDEN.match(lib) or (local_only and NETWORK.match(lib)):
                    # Only the already documented desktop Qt Multimedia dependency
                    # is provisional in development. Direct dependencies always fail.
                    known = (name == "toneferry_desktop" and group != "direct"
                             and "libQt6Multimedia.so.6" in direct
                             and "libQt6Network.so.6" in indirect
                             and re.fullmatch(r"libQt6Network\.so\.6(?:\.\d+)*", lib) is not None)
                    warn = report_only and known and not local_only
                    blocked |= not warn
                    level = "warning" if warn else "error"
                    print(f"::{level}::D-032 {name} {group}: {lib}")
    return int(blocked)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bindir", type=Path)
    parser.add_argument("--playback", type=Path)
    parser.add_argument("--allow-known-qt-network", action="store_true")
    parser.add_argument("--local-only", action="store_true", help="reject network transports on the local playback path")
    parser.add_argument("--require-phases", action="store_true", help="verify all six samples against this desktop")
    args = parser.parse_args()
    if args.require_phases:
        if not args.playback:
            parser.error("--require-phases needs --playback")
        check_phases(args.bindir / "toneferry_desktop", args.playback)
    sys.exit(audit(args.bindir, args.playback, args.allow_known_qt_network, args.local_only))
