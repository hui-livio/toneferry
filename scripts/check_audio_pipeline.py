"""Cross-check RAL-AUDIO-02 frame accounting without opening a physical device."""

from __future__ import annotations

import argparse
import hashlib
import os
import tempfile
from pathlib import Path

from check_flac_boundaries import run_test

TRACKS = {
    "A": ("samplelib-3s.flac", 44100, 2, 140928),
    "C": ("star-spangled-banner.flac", 48000, 2, 4229120),
    "E": ("cellar/60 - mono audio.flac", 44100, 1, 227247),
}


def records(log: Path, prefix: str) -> list[dict[str, str]]:
    return [
        dict(field.split("=", 1) for field in line.split()[1:])
        for line in log.read_text().splitlines()
        if line.startswith(prefix + " ")
    ]


def check(row: dict[str, str], **expected: int | str) -> None:
    for key, value in expected.items():
        if row.get(key) != str(value):
            raise ValueError(f"{key}: expected {value}, got {row.get(key)}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dataset", type=Path, default=Path.home() / "Music/real-audio-test-dataset"
    )
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    args = parser.parse_args()
    root = args.dataset.resolve()
    build = args.build.resolve()
    run = Path(tempfile.mkdtemp(prefix="ral-audio-02-", dir=build))
    print(run, flush=True)
    desktop = run / "desktop.log"
    run_test(
        build / "toneferry_desktop_local_playback_tests",
        "[ral-audio-desktop]",
        desktop,
        dict(
            os.environ,
            QT_QPA_PLATFORM="offscreen",
            QT_STYLE_OVERRIDE="Fusion",
            TONEFERRY_RAL_DATASET=str(root),
        ),
    )
    rows = records(desktop, "RAL-AUDIO-DESKTOP")
    with (run / "results.tsv").open("w") as report:
        print(
            "track",
            "sha256",
            "decoded",
            "media_48k",
            "silence",
            "accepted",
            "consumed",
            sep="\t",
            file=report,
        )
        for (track, (name, rate, channels, frames)), row in zip(
            TRACKS.items(), rows, strict=True
        ):
            source = root / "audio/flac" / name
            log = run / f"{track}.log"
            run_test(
                build / "toneferry_tests",
                "[ral-audio-02]",
                log,
                dict(os.environ, TONEFERRY_RAL_INPUT=str(source)),
            )
            (pcm,) = records(log, "RAL-AUDIO-02")
            check(
                pcm,
                input_rate=rate,
                input_channels=channels,
                input_format="s16",
                decoded_frames=frames,
                output_rate=48000,
                output_channels=2,
                output_format="s16",
                queued_before_drain=1,
                silence_frames=0,
            )
            # en: Compare frame counts across S16 and float output, excluding only the declared drain silence.
            # zh_CN: 跨 S16 和浮点输出核对帧数，只扣除明确记录的排空静音。
            media = int(pcm["resampled_frames"])
            check(pcm, accepted_frames=media, consumed_frames=media)
            check(
                row,
                track=track,
                media_frames=media,
                silence_frames=48000,
                accepted_frames=media + 48000,
                consumed_frames=media + 48000,
            )
            with source.open("rb") as data:
                digest = hashlib.file_digest(data, "sha256").hexdigest()
            print(
                track,
                digest,
                frames,
                media,
                row["silence_frames"],
                row["accepted_frames"],
                row["consumed_frames"],
                sep="\t",
                file=report,
            )
    print("RAL-AUDIO-02 PASS")


if __name__ == "__main__":
    main()
