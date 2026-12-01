#!/usr/bin/env python3
"""Regenerate the original bundled ToneFerry melody; not part of the build."""

import math
from pathlib import Path
import struct
import subprocess

RATE = 44_100
NOTE_FRAMES = 19_845
NOTES_HZ = (261.625565, 329.627557, 391.995436, 523.251131)


def main() -> None:
    samples = bytearray()
    for frequency in NOTES_HZ:
        for frame in range(NOTE_FRAMES):
            phase = math.tau * frequency * frame / RATE
            envelope = min(1.0, frame / (RATE * 0.02), (NOTE_FRAMES - 1 - frame) / (RATE * 0.12))
            sample = round(7_000 * envelope * (0.82 * math.sin(phase) + 0.18 * math.sin(2 * phase)))
            samples.extend(struct.pack("<hh", sample, sample))

    output = Path(__file__).resolve().parents[1] / "assets" / "audio" / "sample.flac"
    subprocess.run(
        ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
         "-f", "s16le", "-ar", str(RATE), "-ac", "2", "-i", "pipe:0",
         "-map_metadata", "-1", "-fflags", "+bitexact", "-flags:a", "+bitexact",
         "-c:a", "flac", "-compression_level", "5", str(output)],
        input=samples,
        check=True,
    )


if __name__ == "__main__":
    main()
