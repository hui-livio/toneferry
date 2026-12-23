#!/usr/bin/env python3
"""Replay a trusted local Ninja desktop link and compare both build and installed bytes."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

from check_release_assets import cache_entry, check_local_codec


DESKTOP = "toneferry_desktop"
CODECS = ("avformat", "avcodec", "avutil", "swresample")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def link_command(build):
    """Use only the final link edge, preserving repeated archives and their order."""
    ninja = cache_entry(build, "CMAKE_MAKE_PROGRAM", "FILEPATH")
    raw = subprocess.check_output([ninja, "-t", "commands", "-s", DESKTOP], cwd=build, text=True)
    tokens = shlex.split(raw)
    if tokens[:2] != [":", "&&"] or tokens[-2:] != ["&&", ":"]:
        raise ValueError("Expected a single CMake Ninja link command")
    command = tokens[2:-2]
    if (command.count("-o") != 1 or command[-1] == "-o" or command[command.index("-o") + 1] != DESKTOP
            or any(arg in ("&&", ";", "||") or arg.startswith("@") for arg in command)):
        raise ValueError("Unsupported desktop link command")

    # Run in a disposable directory. Only inputs are resolved against the build tree.
    for i, arg in enumerate(command):
        if arg.startswith("--dependency-file="):
            command[i] = "--dependency-file=link.d"
        elif not arg.startswith("-") and arg.endswith((".o", ".a")):
            command[i] = str((build / arg).resolve(strict=True))
    for codec in CODECS:
        archive = Path(cache_entry(build, "pkgcfg_lib_TONEFERRY_FFMPEG_" + codec, "FILEPATH"))
        if str(archive.resolve()) not in command:
            raise ValueError(f"Missing checked archive on link line: {codec}")
    return command


def install_relinked(build, work):
    """Apply Qt's actual install-time RUNPATH rewrite to the fresh executable only."""
    script = (build / "src/ui/desktop/cmake_install.cmake").read_text()
    source = f'FILES "{build / DESKTOP}"'
    if script.count(source) != 1:
        raise ValueError("Expected one desktop install input")
    temporary = work / "install.cmake"
    temporary.write_text(script.replace(source, 'FILES "${RELINKED_DESKTOP}"'))
    subprocess.run(["cmake", f"-DRELINKED_DESKTOP={work / DESKTOP}", "-DCMAKE_INSTALL_PREFIX=/usr",
                    "-DCMAKE_INSTALL_COMPONENT=ToneFerryDesktop", "-P", temporary], cwd=work,
                   env={**os.environ, "DESTDIR": str(work / "stage")}, check=True, stdout=subprocess.DEVNULL)
    return work / "stage/usr/bin" / DESKTOP


def verify(build, stage, source):
    check_local_codec(build, stage)
    if source:
        notice = stage / "usr/share/licenses/toneferry/ffmpeg/local-build.txt"
        if digest(source) != notice.read_text().splitlines()[1].split()[0]:
            raise ValueError("FFmpeg source archive digest mismatch")
    command = link_command(build)
    installed = stage / "usr/bin" / DESKTOP
    if installed.is_symlink() or not installed.resolve().is_relative_to(stage):
        raise ValueError("Invalid installed desktop path")
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        output = work / DESKTOP
        subprocess.run(command, cwd=work, check=True, timeout=120)
        before = digest(output)
        if before != digest(build / DESKTOP):
            raise ValueError("Relinked executable differs from the build output")
        after = digest(install_relinked(build, work))
        if after != digest(installed):
            raise ValueError("Relinked executable differs from the installed desktop")
    inputs = {}
    for arg in command:
        if arg.endswith((".a", ".o")):
            path = Path(arg)
            name = str(path.relative_to(build)) if path.is_relative_to(build) else path.name
            inputs[name] = digest(path)
    return {"build_sha256": before, "installed_sha256": after, "inputs": inputs,
            "source_verified": bool(source)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="local Ninja build with existing objects")
    parser.add_argument("--stage", type=Path, required=True, help="unpacked desktop tree containing usr/")
    parser.add_argument("--source", type=Path, help="also check the upstream FFmpeg source tarball")
    args = parser.parse_args()
    try:
        print(json.dumps(verify(args.build.resolve(), args.stage.resolve(), args.source), indent=2, sort_keys=True))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"FFmpeg relink failed: {error}")


if __name__ == "__main__":
    main()
