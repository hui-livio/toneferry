"""Prove that the module-based configure probe accepts and rejects external Iguana installations."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INSTALLED = Path(os.environ.get("TONEFERRY_VCPKG_PREFIX", ROOT / "vcpkg_installed/x64-linux")) / "include"


class IguanaModuleProbe(unittest.TestCase):
    def test_compatible_candidate_and_incompatible_reconfiguration(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            candidate = root / "include"
            for library in ("iguana", "frozen"):
                shutil.copytree(INSTALLED / library, candidate / library)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 4.5)\nproject(IguanaSelection LANGUAGES CXX)\nset(CMAKE_CXX_STANDARD 23)\n'
                f'include("{(ROOT / "cmake/tone_ferry_iguana.cmake").as_posix()}")\n'
                'toneferry_find_iguana(selected)\nfile(WRITE "${CMAKE_BINARY_DIR}/selected" "${selected}")\n',
                encoding="utf-8",
            )
            build = root / "build"
            configure = ["cmake", "-S", root, "-B", build, "-G", "Ninja", f"-DTONEFERRY_VCPKG_PREFIX={root.as_posix()}"]
            if os.name == "nt" and os.environ.get("CXX"):
                configure.append(f'-DCMAKE_CXX_COMPILER={os.environ["CXX"]}')
            subprocess.run(configure, check=True)
            self.assertEqual((build / "selected").read_text(), candidate.as_posix())
            (candidate / "iguana/json_reader.hpp").write_text("/* Incompatible vendor fixture. */\n", encoding="utf-8")
            result = subprocess.run(configure, capture_output=True, text=True, errors="replace")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Incompatible vcpkg Iguana", result.stderr)


if __name__ == "__main__":
    unittest.main()
