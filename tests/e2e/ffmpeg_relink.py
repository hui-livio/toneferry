"""Run the local relink audit, then change one input at a time in a private stage."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


AUDIT = Path(__file__).resolve().parents[2] / "scripts/check_ffmpeg_relink.py"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--stage", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp)
        desktop = stage / "usr/bin/toneferry_desktop"
        notices = stage / "usr/share/licenses/toneferry/ffmpeg"
        desktop.parent.mkdir(parents=True)
        shutil.copyfile(args.stage / desktop.relative_to(stage), desktop)
        shutil.copytree(args.stage / notices.relative_to(stage), notices)

        def run(source, expected=None):
            result = subprocess.run([sys.executable, "-B", AUDIT, "--build", args.build, "--stage", stage,
                                     "--source", source], capture_output=True, text=True, timeout=150)
            if expected:
                if result.returncode == 0 or expected not in result.stderr:
                    raise AssertionError((expected, result.returncode, result.stderr))
            elif result.returncode or not json.loads(result.stdout)["source_verified"]:
                raise AssertionError(result.stderr)

        run(args.source)
        run(notices / "LICENSE.md", "source archive digest mismatch")
        with desktop.open("ab") as stream:
            stream.write(b"changed")
        run(args.source, "differs from the installed desktop")
        shutil.copyfile(args.stage / desktop.relative_to(stage), desktop)
        (notices / "local-build.txt").write_text("changed")
        run(args.source, "Missing or changed local codec notice")


if __name__ == "__main__":
    main()
