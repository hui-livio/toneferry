"""Keep source provenance, Qt inputs and desktop installation rules in sync."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.dont_write_bytecode = True
import check_release_assets as audit


class AssetTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.temp = Path(temp.name)

    def test_repository_inventory(self):
        audit.check_sources(ROOT)

    def test_missing_duplicate_or_unreviewed_asset(self):
        manifest = self.temp / audit.MANIFEST
        manifest.parent.mkdir()
        rows = json.loads((ROOT / audit.MANIFEST).read_text(encoding="utf-8"))
        for row in rows:
            original = ROOT / row["path"]
            copy = self.temp / row["path"]
            copy.parent.mkdir(parents=True, exist_ok=True)
            copy.write_bytes(original.read_bytes())
        for invalid in (rows[:-1], rows + rows[:1], [dict(rows[0], attribution=""), *rows[1:]],
                        [dict(rows[0], license=""), *rows[1:]], [dict(rows[0], revision=""), *rows[1:]]):
            manifest.write_text(json.dumps(invalid), encoding="utf-8")
            with self.assertRaises(ValueError):
                audit.check_sources(self.temp)
        manifest.write_text(json.dumps(rows), encoding="utf-8")
        (self.temp / "assets/audio/sample.flac").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Digest mismatch"):
            audit.check_sources(self.temp)

    def test_generated_inputs_reject_replacements_and_embedded_alpha_zip(self):
        folder = self.temp / "src/ui/desktop/.qt/rcc"
        folder.mkdir(parents=True)
        qrc = folder / "resources.qrc"
        tree = ET.ElementTree(ET.Element("RCC"))
        group = ET.SubElement(tree.getroot(), "qresource", prefix="/toneferry")
        for alias, name in audit.EMBEDDED.items():
            ET.SubElement(group, "file", alias=alias).text = str(ROOT / name)
        tree.write(qrc)
        audit.check_qrc(ROOT, self.temp)
        ET.SubElement(group, "file", alias="local-provider.zip").text = "fixture.zip"
        tree.write(qrc)
        with self.assertRaisesRegex(ValueError, "Unexpected desktop resource"):
            audit.check_qrc(ROOT, self.temp)
        group.remove(group[-1])
        group[0].text = str(ROOT / "LICENSE")
        tree.write(qrc)
        with self.assertRaisesRegex(ValueError, "Qt input mismatch"):
            audit.check_qrc(ROOT, self.temp)
        qrc.unlink()
        with self.assertRaisesRegex(ValueError, "Missing desktop resources"):
            audit.check_qrc(ROOT, self.temp)

    def test_install_with_custom_sdk_and_prefix(self):
        # A tiny CMake project exercises the real rules without requiring Qt or a C++ build.
        sdk = self.temp / "sdk"
        for notice in audit.NOTICES:
            source = sdk / notice
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_text(notice, encoding="utf-8")
        (self.temp / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 4.5)\nproject(Verify LANGUAGES NONE)\n'
            'set(CMAKE_INSTALL_LIBDIR lib)\n'
            'add_custom_target(toneferry_desktop)\nadd_custom_target(toneferry_desktop_local_playback)\n'
            'set(PROJECT_SOURCE_DIR "${SOURCE}")\ninclude("${SOURCE}/cmake/tone_ferry_desktop_assets.cmake")\n',
            encoding="utf-8",
        )
        build = self.temp / "build"
        iguana = sdk / "LICENSE"
        configure = ["cmake", "-S", self.temp, "-B", build, f"-DSOURCE={ROOT}",
                     f"-DTONEFERRY_FLUENT_LICENSE_DIR={sdk}", f"-DTONEFERRY_IGUANA_LICENSE={iguana}"]
        subprocess.run(configure, check=True, stdout=subprocess.PIPE)

        def install(stage, prefix):
            subprocess.run(["cmake", "--install", build, "--prefix", prefix, "--component", "ToneFerryDesktop"],
                           check=True, env=dict(os.environ, DESTDIR=str(stage)), stdout=subprocess.PIPE)

        stage = self.temp / "stage"
        install(stage, "/custom/usr")
        audit.check_stage(ROOT, stage / "custom", sdk, iguana)
        lyrics = stage / "custom/usr/share/toneferry/sample.lrc"
        lyrics.parent.mkdir()
        lyrics.write_text("new lyrics", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Unreviewed external media"):
            audit.check_stage(ROOT, stage / "custom", sdk, iguana)
        lyrics.unlink()
        (stage / "custom/usr/share/licenses/toneferry/LICENSE").write_text("changed", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Staged file mismatch"):
            audit.check_stage(ROOT, stage / "custom", sdk, iguana)
        (sdk / "THIRD_PARTY_NOTICES.md").unlink()
        result = subprocess.run(configure, check=True, capture_output=True, text=True)
        self.assertIn("THIRD_PARTY_NOTICES.md", result.stderr)
        install(stage, "/usr")
        with self.assertRaisesRegex(ValueError, "THIRD_PARTY_NOTICES.md"):
            audit.check_stage(ROOT, stage, sdk, iguana)


if __name__ == "__main__":
    unittest.main()
