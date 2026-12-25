#!/usr/bin/env python3
"""Replay a trusted local Ninja desktop link and compare both build and installed bytes."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

from check_release_assets import NOTICES, cache_entry, check_local_codec


DESKTOP = "toneferry_desktop"
CODECS = ("avformat", "avcodec", "avutil", "swresample")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def link_command(build):
    """Use only the final link edge, preserving repeated archives and their order."""
    ninja = cache_entry(build, "CMAKE_MAKE_PROGRAM", "FILEPATH")
    target = str((build / DESKTOP).resolve(strict=True).relative_to(build))
    raw = subprocess.check_output([ninja, "-t", "commands", "-s", target], cwd=build, text=True)
    tokens = shlex.split(raw)
    if tokens[:2] != [":", "&&"] or tokens[-2:] != ["&&", ":"]:
        raise ValueError("Expected a single CMake Ninja link command")
    command = tokens[2:-2]
    if (command.count("-o") != 1 or command[-1] == "-o" or command[command.index("-o") + 1] != target
            or any(arg in ("&&", ";", "||") or arg.startswith("@") for arg in command)):
        raise ValueError("Unsupported desktop link command")

    command[command.index("-o") + 1] = DESKTOP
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
    source = f'FILES "{(build / DESKTOP).resolve(strict=True)}"'
    if script.count(source) != 1:
        raise ValueError("Expected one desktop install input")
    temporary = work / "install.cmake"
    temporary.write_text(script.replace(source, 'FILES "${RELINKED_DESKTOP}"'))
    subprocess.run(["cmake", f"-DRELINKED_DESKTOP={work / DESKTOP}", "-DCMAKE_INSTALL_PREFIX=/usr",
                    "-DCMAKE_INSTALL_COMPONENT=ToneFerryDesktop", "-P", temporary], cwd=work,
                   env={**os.environ, "DESTDIR": str(work / "stage")}, check=True, stdout=subprocess.DEVNULL)
    return work / "stage/usr/bin" / DESKTOP


def input_name(path, build):
    return str(path.relative_to(build)) if path.is_relative_to(build) else path.name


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
            name = input_name(path, build)
            inputs[name] = digest(path)
    return {"build_sha256": before, "installed_sha256": after, "inputs": inputs,
            "source_verified": bool(source)}


def check_export_paths(kit, build):
    """Reject local paths in the copied bytes, including unused members of static libraries."""
    roots = (Path.home(), Path(__file__).resolve().parents[1], build)
    markers = [os.fsencode(root) + b"/" for root in roots if root != Path("/")]
    markers.extend((b"/home/", b"/root/", b"/Users/"))
    for path in kit.rglob("*"):
        if not path.is_file():
            continue
        data = path.read_bytes()
        if any(marker in data for marker in markers):
            raise ValueError(f"Local path in relink material: {path.relative_to(kit)}")
        if path.parent == kit / "inputs" and path.name in {f"lib{name}.a" for name in CODECS}:
            # A different build host can have an unrelated home and checkout location.
            if data.count(b"--prefix=") != 1 or b"--prefix=/usr " not in data:
                raise ValueError(f"Unexpected FFmpeg build prefix: {path.name}")


def export_kit(build, stage, source, destination, result):
    """Export only the verified link inputs and notices. Never copy the build tree or local environment."""
    if destination.exists() or destination.is_symlink():
        raise ValueError("Use a new relink directory")
    scripts = Path(__file__).resolve().parent
    command = link_command(build)
    inputs = {}
    codecs = [f"inputs/lib{name}.a" for name in CODECS]
    for index, arg in enumerate(command):
        path = Path(arg)
        if arg.endswith((".o", ".a")):
            name = f"inputs/{path.name}"
            if path != inputs.setdefault(name, path):
                raise ValueError(f"Conflicting input: {name}")
            command[index] = name
        elif "/" in arg and not arg.startswith("/usr/"):
            raise ValueError(f"Nonportable link argument: {arg}")

    # CMake reserves colon padding for the Qt desktop install RUNPATH.
    padding = [arg.removeprefix("-Wl,-rpath,") for arg in command if arg.startswith("-Wl,-rpath,")]
    if len(padding) != 1 or set(padding[0]) != {":"}:
        raise ValueError("Expected an empty Linux desktop RUNPATH placeholder")
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        kit = Path(tmp) / "kit"
        (kit / "inputs").mkdir(parents=True)
        for name, path in inputs.items():
            shutil.copyfile(path, kit / name)
        notices = stage / "usr/share/licenses/toneferry"
        for name in ("LICENSE", "NOTICE", "release_assets.json", "iguana/LICENSE", "ormpp/LICENSE",
                     "ffmpeg/local-build.txt", "ffmpeg/COPYING.LGPLv2.1", "ffmpeg/LICENSE.md",
                     *(f"FluentQt/{name}" for name in NOTICES)):
            path = notices / name
            if not path.resolve().is_relative_to(notices) or path.is_symlink():
                raise ValueError("Unexpected link in licenses")
            target = kit / "licenses" / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
        archive = (notices / "ffmpeg/local-build.txt").read_text().splitlines()[1].split()[1]
        shutil.copyfile(source, kit / archive)
        for script in ("build_local_ffmpeg.sh", "relink_desktop.py"):
            shutil.copyfile(scripts / script, kit / script)
        # Keep Qt's Linux install rewrite isolated from the original installation script and paths.
        (kit / "install-rpath.cmake").write_text(
            f'file(RPATH_CHANGE FILE "toneferry_desktop" OLD_RPATH "{padding[0]}" '
            'NEW_RPATH [[$ORIGIN:$ORIGIN/../lib]])\n')
        files = {str(path.relative_to(kit)): digest(path) for path in sorted(kit.rglob("*")) if path.is_file()}
        if any(files[name] != result["inputs"][input_name(path, build)]
               for name, path in inputs.items()):
            raise ValueError("Link inputs changed while exporting")
        if files[archive] != (kit / "licenses/ffmpeg/local-build.txt").read_text().splitlines()[1].split()[0]:
            raise ValueError("Source archive changed while exporting")
        manifest = {"command": command, "codecs": codecs, "files": files, "build_sha256": result["build_sha256"],
                    "installed_sha256": result["installed_sha256"]}
        (kit / "relink.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        check_export_paths(kit, build)
        subprocess.run([sys.executable, "-I", "-B", kit / "relink_desktop.py"], cwd=tmp,
                       check=True, stdout=subprocess.DEVNULL, timeout=160)
        kit.rename(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="local Ninja build with existing objects")
    parser.add_argument("--stage", type=Path, required=True, help="unpacked desktop tree containing usr/")
    parser.add_argument("--source", type=Path, help="also check the upstream FFmpeg source tarball")
    parser.add_argument("--export", type=Path, help="write a standalone relink kit to a new directory")
    args = parser.parse_args()
    if args.export and not args.source:
        parser.error("--export requires --source")
    try:
        build, stage = args.build.resolve(), args.stage.resolve()
        result = verify(build, stage, args.source)
        if args.export:
            export_kit(build, stage, args.source, args.export, result)
        print(json.dumps(result, indent=2, sort_keys=True))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"FFmpeg relink failed: {error}")


if __name__ == "__main__":
    main()
