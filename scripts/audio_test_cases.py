"""Build isolated local playback cases from the downloader's verified recordings."""

import base64
import csv
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

# Folder, extension, FFmpeg encoder, expected codec, native artwork and lyric tags.
FORMATS = [
    ("flac", "flac", "flac", "flac", True),
    ("mp3", "mp3", "libmp3lame", "mp3", True),
    ("aac-m4a", "m4a", "aac", "aac", True),
    ("alac", "m4a", "alac", "alac", True),
    ("adts", "aac", "aac", "aac", False),
    ("wav", "wav", "pcm_s16le", "pcm_s16le", False),
    ("vorbis", "ogg", "libvorbis", "vorbis", True),
    ("opus", "opus", "libopus", "opus", True),
    ("aiff", "aiff", "pcm_s16be", "pcm_s16be", False),
    ("wavpack", "wv", "wavpack", "wavpack", False),
    ("wma", "wma", "wmav2", "wmav2", False),
]


LYRICS = """[ar:Amy Broadbent - U.S. Navy Band]
[ti:The Star-Spangled Banner]
[00:01.49]O say can you see, by the dawn's early light,
[00:10.74]What so proudly we hailed at the twilight's last gleaming,
[00:21.22]Whose broad stripes and bright stars through the perilous fight,
[00:30.67]O'er the ramparts we watched, were so gallantly streaming?
[00:41.78]And the rockets' red glare, the bombs bursting in air,
[00:51.00]Gave proof through the night that our flag was still there.
[01:00.73]O say does that star-spangled banner yet wave
[01:11.71]O'er the land of the free and the home of the brave?"""


def check_encoders():
    output = subprocess.check_output(["ffmpeg", "-hide_banner", "-encoders"], text=True)
    available = {line.split()[1] for line in output.splitlines()
                 if line.lstrip().startswith("A") and len(line.split()) >= 2}
    missing = {fmt[2] for fmt in FORMATS} - available
    if missing:
        raise SystemExit("Missing FFmpeg audio encoders: " + ", ".join(sorted(missing)))


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def pcm_hash(path):
    return subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-xerror",
                                    "-i", path, "-map", "0:a:0", "-f", "hash", "-"])


def inspect(path, codec, channels, cover, embedded, external):
    probe = subprocess.check_output([
        "ffprobe", "-v", "error", "-show_streams", "-show_format", "-of", "json", path
    ])
    info = json.loads(probe)
    audio, = [s for s in info["streams"] if s["codec_type"] == "audio"]
    tags = {k.lower(): v for source in (info["format"], audio)
            for k, v in source.get("tags", {}).items()}
    picture = any(s["disposition"]["attached_pic"] for s in info["streams"])
    rate = 44100 if channels == 6 and codec != "opus" else 48000
    actual = (audio["codec_name"], audio["channels"], int(audio["sample_rate"]),
              picture, tags.get("lyrics", ""))
    if actual != (codec, channels, rate, cover == "embedded", embedded):
        raise ValueError(f"Unexpected audio or metadata in {path}")
    duration = float(info["format"]["duration"])
    for minutes, seconds in re.findall(r"\[(\d+):(\d+\.\d+)\]", embedded or external):
        if 60 * int(minutes) + float(seconds) > duration:
            raise ValueError(f"Lyric timestamp past end of {path}")
    return [codec, rate, channels, audio.get("channel_layout", ""),
            cover, int(bool(embedded)), int(bool(external)), duration]


def sync_sidecar(path, expected):
    if path.exists():
        if expected is None or path.read_bytes() != expected:
            raise ValueError(f"Conflicting sidecar: {path}")
    elif expected is not None:
        with path.open("xb") as out:
            out.write(expected)


def ensure_audio(root, target, cmd, cache, tmp):
    # The recipe binds the cached output to the verified input bytes and encoder options.
    key = str(target.relative_to(root))
    recipe = [digest(arg) if isinstance(arg, Path) else arg for arg in cmd]
    signature = hashlib.sha256(json.dumps(recipe).encode()).hexdigest()
    previous = cache.get(key)
    if target.exists() and previous:
        if previous != [signature, digest(target)]:
            raise ValueError(f"Cached audio or recipe changed, preserving {target}")
        return
    reference = tmp / target.name
    subprocess.run([*cmd, "-y", reference], check=True)
    if target.exists():
        # Legacy Ogg files have random stream serials. Compare the decoded audio
        # before trusting an untracked copy, even if the tags and duration match.
        if digest(reference) != digest(target) and pcm_hash(reference) != pcm_hash(target):
            raise ValueError(f"Conflicting recording: {target}")
    else:
        target.parent.mkdir(parents=True, exist_ok=True)
        reference.rename(target)
    cache[key] = [signature, digest(target)]


def prepare(root, inputs, tmp, cache):
    song = root / "sources/song.oga"
    art = root / "sources/cover.png"
    surround = root / "audio/flac/cellar/41 - 6 channels (5.1).flac"
    ffmpeg = ["ffmpeg", "-nostdin", "-v", "error", "-xerror"]
    if "piano" in inputs:
        cmd = [*ffmpeg, "-i", root / "audio/ogg/aria.ogg", "-map", "0:a:0",
               "-map_metadata", "0:s:a:0", "-c:a", "flac", "-sample_fmt", "s16"]
        ensure_audio(root, root / "audio/flac/巴赫 - Goldberg Variations (Aria).flac", cmd, cache, tmp)
    if "art" in inputs:
        png = art.read_bytes()
        width, height, depth = struct.unpack(">IIB", png[16:25])
        # Ogg stores artwork in a base64 FLAC picture block.
        header = struct.pack(">II9sIIIIII", 3, 9, b"image/png", 0, width, height, depth, 0, len(png))
        picture = base64.b64encode(header + png).decode()
    rows = []
    for folder, ext, encoder, codec, native in FORMATS:
        profiles = []
        if "song" in inputs:
            profiles.extend(["lrc-only", "bare", "mono"])
            if native:
                profiles.append("embedded-only")
            if "art" in inputs:
                profiles.extend(["full", "cover-only"])
                if folder in {"flac", "mp3", "aac-m4a"}:
                    profiles.append("base")
        if "surround" in inputs and folder in {"wav", "alac", "aac-m4a", "opus"}:
            profiles.append("surround")
        for profile in profiles:
            multi = profile == "surround"
            channels = 6 if multi else 1 if profile == "mono" else 2
            name = "channel-check" if multi else "star-spangled-banner"
            directory = root / "scenarios" / folder / profile
            if profile == "base":
                directory = root / "audio" / ext
            path = directory / f"{name}.{ext}"
            cover = "none"
            if profile in {"full", "cover-only", "base"}:
                cover = "embedded" if native else "external"
            embedded = LYRICS if native and profile in {"full", "embedded-only", "base"} else ""
            external = LYRICS + "\n" if profile in {"full", "lrc-only", "base"} else ""
            cmd = [*ffmpeg, "-i", surround if multi else song]
            if cover == "embedded" and ext in {"ogg", "opus"}:
                cmd += ["-metadata", "METADATA_BLOCK_PICTURE=" + picture]
            elif cover == "embedded":
                cmd += ["-i", art, "-map", "1:v:0", "-c:v", "copy", "-disposition:v", "attached_pic"]
            cmd += ["-map", "0:a:0", "-map_metadata", "-1", "-ac", str(channels), "-c:a", encoder]
            if encoder in {"flac", "alac", "wavpack"}:
                cmd += ["-sample_fmt", "s16p" if encoder != "flac" else "s16"]
            if encoder in {"libmp3lame", "aac", "libopus", "wmav2"}:
                bitrate = "192k" if profile == "base" else "384k" if multi else "160k"
                cmd += ["-b:a", bitrate]
            if profile not in {"bare", "mono", "surround"}:
                cmd += ["-metadata", "title=The Star-Spangled Banner",
                        "-metadata", "artist=Amy Broadbent - U.S. Navy Band"]
            if embedded:
                cmd += ["-metadata", "lyrics=" + embedded]
            ensure_audio(root, path, cmd, cache, tmp)
            row = inspect(path, codec, channels, cover, embedded, external)
            sync_sidecar(path.with_suffix(".lrc"), external.encode() if external else None)
            sync_sidecar(path.with_suffix(".png"), png if cover == "external" else None)
            if profile != "base":
                rows.append([path.relative_to(root / "scenarios"), *row])
    return rows


def main(root, inputs):
    index = root / "metadata/transcodes.json"
    cache = json.loads(index.read_text()) if index.exists() else {}
    with TemporaryDirectory(dir=root) as tmp:
        rows = prepare(root, inputs, Path(tmp), cache)
        updated = Path(tmp) / index.name
        updated.write_text(json.dumps(cache, indent=2, ensure_ascii=False))
        updated.replace(index)
        with (root / "metadata/scenarios.tsv").open("w", newline="") as out:
            writer = csv.writer(out, delimiter="\t", lineterminator="\n")
            writer.writerow(["FILE", "CODEC", "RATE", "CHANNELS", "LAYOUT", "COVER",
                             "EMBEDDED_LYRICS", "LRC", "DURATION"])
            writer.writerows(rows)


if __name__ == "__main__":
    if sys.argv[1:] == ["--check-encoders"]:
        check_encoders()
    else:
        main(Path(sys.argv[1]), set(sys.argv[2:]))
