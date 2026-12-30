"""Prove that the module-based configure probe accepts and rejects external Iguana installations."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INSTALLED = ROOT / "vcpkg_installed/x64-linux/include"


class IguanaModuleProbe(unittest.TestCase):
    def test_compatible_candidate_and_incompatible_reconfiguration(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            candidate = root / "include"
            candidate.symlink_to(INSTALLED, target_is_directory=True)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 4.5)\nproject(IguanaSelection LANGUAGES CXX)\nset(CMAKE_CXX_STANDARD 23)\n'
                f'include("{(ROOT / "cmake/tone_ferry_iguana.cmake").as_posix()}")\n'
                'toneferry_find_iguana(selected)\nfile(WRITE "${CMAKE_BINARY_DIR}/selected" "${selected}")\n',
                encoding="utf-8",
            )
            build = root / "build"
            configure = ["cmake", "-S", root, "-B", build, "-G", "Ninja", f"-DTONEFERRY_VCPKG_PREFIX={root}"]
            subprocess.run(configure, check=True)
            self.assertEqual((build / "selected").read_text(), str(candidate))
            candidate.unlink()
            (candidate / "iguana").mkdir(parents=True)
            (candidate / "iguana/json_reader.hpp").write_text("/* Incompatible vendor fixture. */\n", encoding="utf-8")
            result = subprocess.run(configure, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Incompatible vcpkg Iguana", result.stderr)


if __name__ == "__main__":
    unittest.main()
