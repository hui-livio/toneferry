"""Offline regressions for the optional audio fixture generator."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[2] / "scripts"
sys.path.insert(0, str(SCRIPTS))
import audio_test_cases as cases
import audio_test_catalog as catalog


class AudioDataset(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        (self.root / "metadata").mkdir()

    def test_missing_encoder_before_any_download(self):
        with patch.object(subprocess, "check_output", return_value=" A....D flac FLAC"):
            with self.assertRaisesRegex(SystemExit, "libopus"):
                cases.check_encoders()

    def test_download_failure_is_not_success(self):
        # No network, codecs or user files required. Force all transfers to fail.
        for command in ("curl", "ffprobe"):
            (self.root / command).symlink_to("/usr/bin/false")
        (self.root / "python").symlink_to(sys.executable)
        encoders = "\n".join(" A....D " + fmt[2] for fmt in cases.FORMATS)
        ffmpeg = self.root / "ffmpeg"
        ffmpeg.write_text("#!/bin/sh\necho '" + encoders + "'\n")
        ffmpeg.chmod(0o755)
        result = subprocess.run(["bash", SCRIPTS / "download-audio-test-dataset.sh"],
                                env={**os.environ, "HOME": str(self.root),
                                     "PATH": f"{self.root}:/usr/bin:/bin"},
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("failed for audio/mp3/samplelib-3s.mp3", result.stdout)
        self.assertIn("INCOMPLETE", result.stdout)

    def test_cache_rejects_replaced_output_or_changed_recipe(self):
        target = self.root / "a.flac"
        target.write_bytes(b"original")
        cache = {}
        with tempfile.TemporaryDirectory() as tmp:
            def encode(cmd, **kwargs):
                cmd[-1].write_bytes(b"original")
            with patch.object(subprocess, "run", side_effect=encode):
                cases.ensure_audio(self.root, target, ["encode"], cache, Path(tmp))
            with self.assertRaises(ValueError):
                cases.ensure_audio(self.root, target, ["different"], cache, Path(tmp))
            target.write_bytes(b"other")
            with self.assertRaises(ValueError):
                cases.ensure_audio(self.root, target, ["encode"], cache, Path(tmp))
        self.assertEqual(target.read_bytes(), b"other")

    def test_unindexed_recording_must_match_reference_pcm(self):
        target = self.root / "unverified.ogg"
        target.write_bytes(b"wrong")
        with tempfile.TemporaryDirectory() as tmp:
            def encode(cmd, **kwargs):
                cmd[-1].write_bytes(b"reference")
            with patch.object(subprocess, "run", side_effect=encode), \
                    patch.object(cases, "pcm_hash", side_effect=[b"a", b"b"]):
                with self.assertRaisesRegex(ValueError, "Conflicting recording"):
                    cases.ensure_audio(self.root, target, ["encode"], {}, Path(tmp))
        self.assertEqual(target.read_bytes(), b"wrong")

    def test_short_unrelated_track_cannot_take_lyrics(self):
        info = {"streams": [{"codec_type": "audio", "codec_name": "flac", "channels": 2,
                             "sample_rate": "48000", "disposition": {"attached_pic": 0}}],
                "format": {"duration": "3.2"}}
        with patch.object(subprocess, "check_output", return_value=json.dumps(info)):
            with self.assertRaisesRegex(ValueError, "timestamp"):
                cases.inspect(self.root / "a.flac", "flac", 2, "none", "", cases.LYRICS)

    def test_sidecars_recover_without_overwriting_conflicts(self):
        for name in ("a.lrc", "a.png"):
            path = self.root / name
            cases.sync_sidecar(path, b"expected")
            path.unlink()
            cases.sync_sidecar(path, b"expected")
            with self.assertRaises(ValueError):
                cases.sync_sidecar(path, b"other")
            self.assertEqual(path.read_bytes(), b"expected")

    def test_dependencies_are_independent(self):
        (self.root / "sources").mkdir()
        (self.root / "sources/cover.png").write_bytes(bytes(32))
        with patch.object(cases, "ensure_audio"), patch.object(cases, "inspect", return_value=[]), \
                patch.object(cases, "sync_sidecar"):
            for inputs, expected in [({"song", "art", "surround"}, 65),
                                     ({"song", "art"}, 61), ({"surround"}, 4)]:
                self.assertEqual(len(cases.prepare(self.root, inputs, self.root, {})), expected)

    def test_non_audio_files_are_ignored_and_bad_audio_is_reported(self):
        directory = self.root / "audio"
        directory.mkdir()
        for name in ("README.txt", ".DS_Store", "cover.jpg", "bad.flac"):
            (directory / name).touch()
        with patch.object(catalog, "describe", side_effect=ValueError("no audio")) as probe:
            errors = catalog.catalog(self.root)
        probe.assert_called_once_with(directory / "bad.flac", self.root)
        self.assertIn("bad.flac", errors[0])
        self.assertTrue((self.root / "metadata/songs.html").exists())


if __name__ == "__main__":
    unittest.main()
