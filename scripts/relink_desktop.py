"""Replay a trusted ToneFerry relink kit with only Python, CMake and the matching system toolchain."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def replay(root, output, codec_dir):
    manifest = json.loads((root / "relink.json").read_text())
    for name, expected in manifest["files"].items():
        path = root / name
        if path.is_symlink() or not path.resolve().is_relative_to(root) or digest(path) != expected:
            raise ValueError(f"Relink material mismatch: {name}")
    command = manifest["command"]
    for index, arg in enumerate(command):
        if arg.startswith("inputs/"):
            path = root / arg
            if codec_dir and arg in manifest["codecs"]:
                path = codec_dir / path.name
            command[index] = str(path.resolve(strict=True))

    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        binary = work / "toneferry_desktop"
        subprocess.run(command, cwd=work, check=True, timeout=120)
        before = digest(binary)
        if not codec_dir and before != manifest["build_sha256"]:
            raise ValueError("Build digest mismatch")
        subprocess.run(["cmake", "-P", root / "install-rpath.cmake"], cwd=work, check=True,
                       stdout=subprocess.DEVNULL, timeout=30)
        after = digest(binary)
        if not codec_dir and after != manifest["installed_sha256"]:
            raise ValueError("Installed digest mismatch")
        if output:
            with output.open("xb") as target, binary.open("rb") as source:
                shutil.copyfileobj(source, target)
            output.chmod(0o755)
        print(json.dumps({"build_sha256": before, "installed_sha256": after,
                          "original_verified": codec_dir is None}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, help="save the relinked executable to a new file")
    parser.add_argument("--codec-dir", type=Path, help="replace all four FFmpeg archives; skips original binary comparison")
    args = parser.parse_args()
    try:
        replay(Path(__file__).resolve().parent, args.output, args.codec_dir)
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Standalone relink failed: {error}")
