"""Run RAL-DEC-02/03 in fresh decoder and offscreen desktop processes."""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import subprocess
import tempfile
from pathlib import Path

from check_flac_pcm import compare

# en: Refuse to classify changed FFmpeg output as a successful rejection.
# zh_CN: FFmpeg 输出规格改变时，不能把拒绝解码直接判为通过。
FORMATS = {
    50: "s16,48000,2",
    56: "s16,44100,2",
    28: "s32,96000,2",
    33: "s32,192000,2",
    37: "s32,96000,2",
    41: "s16,44100,6",
    43: "s16,44100,8",
}


def verify_format(source: Path, expected: str) -> None:
    actual = subprocess.check_output(
        [
            "ffprobe",
            "-v",
            "error",
            "-select_streams",
            "a:0",
            "-show_entries",
            "stream=sample_fmt,sample_rate,channels",
            "-of",
            "csv=p=0",
            source,
        ],
        text=True,
        timeout=30,
    ).strip()
    if actual != expected:
        raise ValueError(f"{source.name}: expected {expected}, got {actual}")


def run_test(binary: Path, tag: str, log: Path, env: dict[str, str]) -> None:
    with log.open("w") as stream:
        subprocess.run(
            [binary, tag, "--rng-seed", "2858949179"],
            env=env,
            stdout=stream,
            stderr=subprocess.STDOUT,
            timeout=75,
            check=True,
        )
    if "All tests passed" not in log.read_text():
        raise ValueError(f"No passing test for {tag}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dataset", type=Path, default=Path.home() / "Music/real-audio-test-dataset"
    )
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    args = parser.parse_args()
    base = args.dataset.resolve() / "audio/flac"
    recovery = base / "samplelib-6s.flac"
    verify_format(recovery, "s16,44100,2")
    build = args.build.resolve()
    decoder = (build / "toneferry_tests").resolve(strict=True)
    desktop = (build / "toneferry_desktop_local_playback_tests").resolve(strict=True)
    run = Path(tempfile.mkdtemp(prefix="ral-boundaries-", dir=build))
    print(run, flush=True)
    failures = 0
    with (run / "results.tsv").open("w") as report:
        for number, spec in FORMATS.items():
            (source,) = (base / "cellar").glob(f"{number} - *.flac")
            verify_format(source, spec)
            with source.open("rb") as data:
                digest = hashlib.file_digest(data, "sha256").hexdigest()
            supported = number in (50, 56)
            folder = run / str(number)
            folder.mkdir()
            env = dict(
                os.environ,
                TONEFERRY_RAL_INPUT=str(source),
                TONEFERRY_RAL_RECOVERY=str(recovery),
                TONEFERRY_RAL_EXPECT="supported" if supported else "unsupported",
                QT_QPA_PLATFORM="offscreen",
                QT_STYLE_OVERRIDE="Fusion",
            )
            for layer in ("decoder", "desktop"):
                try:
                    if layer == "desktop":
                        run_test(desktop, "[ral-desktop]", folder / "desktop.log", env)
                    elif supported:
                        compare(decoder, source, folder, source.name, metrics=True)
                        if not re.search(
                            r"RAL-DEC-02 read_bytes=[1-9]\d* first_frame_ns=\d+ peak_rss_kib=[1-9]\d* reason=ok",
                            (folder / "test.log").read_text(),
                        ):
                            raise ValueError("Missing decoder metrics")
                    else:
                        run_test(decoder, "[ral-dec-03]", folder / "test.log", env)
                except (OSError, subprocess.SubprocessError, ValueError) as error:
                    status = "FAIL"
                    failures += 1
                    print(number, layer, type(error).__name__, flush=True)
                else:
                    status = "PASS"
                print(
                    source.relative_to(args.dataset.resolve()),
                    digest,
                    spec,
                    layer,
                    status,
                    sep="\t",
                    file=report,
                    flush=True,
                )
                print(number, layer, status, flush=True)
    return int(failures != 0)


if __name__ == "__main__":
    raise SystemExit(main())
