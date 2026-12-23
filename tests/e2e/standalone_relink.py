"""Export a trusted kit and relink it offline with the source and original build trees absent."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def exercise(args, root):
    exporter = Path(__file__).resolve().parents[2] / "scripts/check_ffmpeg_relink.py"
    kit = root / "relocated materials"
    report = json.loads(subprocess.check_output([
        sys.executable, "-B", exporter, "--build", args.build, "--stage", args.stage,
        "--source", args.source, "--export", kit], timeout=320))
    command = ["bwrap", "--unshare-net", "--ro-bind", "/usr", "/usr", "--symlink", "/usr/bin", "/bin",
               "--symlink", "/usr/lib", "/lib", "--symlink", "/usr/lib", "/lib64", "--dev", "/dev",
               "--proc", "/proc", "--tmpfs", "/tmp", "--ro-bind", kit, "/kit", "--chdir", "/tmp",
               "--clearenv", "--setenv", "PATH", "/usr/bin", "--setenv", "HOME", "/tmp",
               "/usr/bin/python3", "-I", "-B", "/kit/relink_desktop.py", "--output", "/tmp/player"]
    original = json.loads(subprocess.check_output(command, timeout=160))
    if not original["original_verified"] or original["installed_sha256"] != report["installed_sha256"]:
        raise AssertionError(original)
    replaced = json.loads(subprocess.check_output([*command, "--codec-dir", "/kit/inputs"], timeout=160))
    if replaced["original_verified"] or replaced["installed_sha256"] != report["installed_sha256"]:
        raise AssertionError(replaced)
    for path in (kit / "inputs/libavcodec.a", kit / "licenses/ffmpeg/LICENSE.md"):
        size = path.stat().st_size
        with path.open("ab") as stream:
            stream.write(b"changed")
        failed = subprocess.run(command, capture_output=True, text=True, timeout=160)
        if not failed.returncode or "Relink material mismatch" not in failed.stderr:
            raise AssertionError(failed.stderr)
        with path.open("r+b") as stream:
            stream.truncate(size)
    print(json.dumps(original))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("build", "stage", "source"):
        parser.add_argument("--" + argument, type=Path, required=True)
    with tempfile.TemporaryDirectory() as tmp:
        exercise(parser.parse_args(), Path(tmp))
