"""Run RAL-DEC-01 against the local catalog without opening an audio device."""

from __future__ import annotations

import argparse
import filecmp
import hashlib
import json
import os
import struct
import subprocess
import tempfile
from pathlib import Path

FFMPEG = ["ffmpeg", "-nostdin", "-v", "error", "-xerror"]


def samples(root: Path) -> list[Path]:
    base = root / "audio/flac"
    paths = [
        base / name
        for name in (
            "filesamples-sample1.flac",
            "samplelib-3s.flac",
            "samplelib-6s.flac",
            "star-spangled-banner.flac",
            "巴赫 - Goldberg Variations (Aria).flac",
        )
    ]
    for number in (56, 57, 58, 60):
        matches = list((base / "cellar").glob(f"{number} - *.flac"))
        if len(matches) != 1:
            raise ValueError(f"Expected one CELLAR {number} file, found {len(matches)}")
        paths.extend(matches)
    for profile in ("bare", "cover-only", "embedded-only", "full", "lrc-only", "mono"):
        paths.append(root / "scenarios/flac" / profile / "star-spangled-banner.flac")
    for path in paths:
        if not path.is_file():
            raise FileNotFoundError(path.relative_to(root))
    return paths


def compare(
    binary: Path, source: Path, folder: Path, label: str, *, metrics: bool = False
) -> str:
    reference = folder / "reference.s16le"
    output = folder / "decoded.s16le"
    if label == "known-stereo":
        # en: Build the oracle before encoding, independent of FFmpeg decoding.
        # zh_CN: 编码前直接构造参考样值，不依赖 FFmpeg 解码结果。
        rate, channels = 44100, 2
        reference.write_bytes(
            b"".join(struct.pack("<hh", i - 32768, 32767 - 2 * i) for i in range(5001))
        )
        subprocess.run(
            [
                *FFMPEG,
                "-f",
                "s16le",
                "-ar",
                str(rate),
                "-ac",
                "2",
                "-i",
                reference,
                source,
            ],
            check=True,
            timeout=60,
        )
    else:
        probe = subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-select_streams",
                "a:0",
                "-show_entries",
                "stream=sample_rate,channels",
                "-of",
                "json",
                source,
            ],
            timeout=60,
        )
        (stream,) = json.loads(probe)["streams"]
        rate, channels = int(stream["sample_rate"]), int(stream["channels"])
        mono = source.parent.name == "mono" or source.name.startswith("60 - ")
        if channels != (1 if mono else 2):
            raise ValueError(f"Unexpected channel count: {channels}")
        subprocess.run(
            [*FFMPEG, "-i", source, "-map", "0:a:0", "-f", "s16le", reference],
            check=True,
            timeout=60,
        )
    with source.open("rb") as data:
        digest = hashlib.file_digest(data, "sha256").hexdigest()
    env = dict(
        os.environ,
        TONEFERRY_RAL_METRICS="1" if metrics else "0",
        TONEFERRY_RAL_INPUT=str(source),
        TONEFERRY_RAL_REFERENCE=str(reference),
        TONEFERRY_RAL_OUTPUT=str(output),
        TONEFERRY_RAL_RATE=str(rate),
        TONEFERRY_RAL_CHANNELS=str(channels),
    )
    with (folder / "test.log").open("w") as log:
        result = subprocess.run(
            [binary, "[ral-dec-01]", "--rng-seed", "2858949179"],
            env=env,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=60,
            check=False,
        )
    lines = (folder / "test.log").read_text().splitlines()
    summary = next((line for line in lines if line.startswith("RAL-DEC-01 ")), "")
    frames, remainder = divmod(reference.stat().st_size, channels * 2)
    expected = (
        f"RAL-DEC-01 rate={rate} channels={channels} frames={frames} "
        f"reference_frames={frames} first_diff_frame=-1 first_diff_channel=-1"
    )
    if (
        result.returncode
        or not frames
        or remainder
        or summary != expected
        or not filecmp.cmp(reference, output, shallow=False)
    ):
        raise ValueError(
            summary or f"Missing comparison result, exit {result.returncode}"
        )
    return f"{digest} {summary}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dataset", type=Path, default=Path.home() / "Music/real-audio-test-dataset"
    )
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    args = parser.parse_args()
    root = args.dataset.resolve()
    binary = (args.build / "toneferry_tests").resolve(strict=True)
    paths = samples(root)
    run = Path(tempfile.mkdtemp(prefix="ral-dec-01-", dir=binary.parent))
    print(run, flush=True)
    failures = 0
    with (run / "results.tsv").open("w") as report:
        for index, path in enumerate([*paths, None], start=1):
            folder = run / f"{index:02}"
            folder.mkdir()
            label = str(path.relative_to(root)) if path else "known-stereo"
            try:
                detail = compare(binary, path or folder / "known.flac", folder, label)
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                failures += 1
                detail = (
                    str(error)
                    .replace(str(root), "<dataset>")
                    .replace(str(run), "<run>")
                )
                status = "FAIL"
            else:
                status = "PASS"
            print(folder.name, label, status, detail, sep="\t", file=report, flush=True)
            print(folder.name, label, status, detail, flush=True)
    return int(failures != 0)


if __name__ == "__main__":
    raise SystemExit(main())
