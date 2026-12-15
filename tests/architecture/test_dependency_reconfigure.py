"""Exercise dependency changes without clearing the CMake build directory."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DependencyReconfigure(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def configure(self, source, *args, error=None):
        result = subprocess.run(
            ["cmake", "-S", source, "-B", self.root / "build", "-G", "Ninja", *args],
            env={**os.environ, "PKG_CONFIG_PATH": os.pathsep.join([str(self.root), os.getenv("PKG_CONFIG_PATH", "")])},
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if error is None:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn(error, " ".join(result.stdout.split()))

    def test_pkg_config_removal_and_recovery(self):
        (self.root / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 4.5)
project(Probe NONE)
include("{ROOT}/cmake/tone_ferry_dependencies.cmake")
toneferry_require_package(PkgConfig pkgconf)
toneferry_require_modules(TONEFERRY_PROBE probe toneferry-probe)
get_target_property(libs PkgConfig::TONEFERRY_PROBE INTERFACE_LINK_LIBRARIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/resolved" "${{libs}}")
''')
        pc = self.root / "toneferry-probe.pc"
        metadata = "Name: toneferry-probe\nDescription: configure test\nVersion: 1\n"
        for prefix in ("first prefix", "second prefix"):
            library = self.root / prefix / "libtoneferry_probe.so"
            library.parent.mkdir()
            library.touch()
            pc.write_text(metadata + f'Libs: -L"{library.parent}" -ltoneferry_probe\n')
            self.configure(self.root)
            self.assertEqual((self.root / "build/resolved").read_text(), str(library))
        pc.unlink()
        self.configure(self.root, error="sudo pacman -S --needed probe")
        pc.write_text(metadata)
        self.configure(self.root)

    def test_quickjs_header_and_library_versions(self):
        (self.root / "qjsConfig.cmake").write_text('''add_library(qjs SHARED IMPORTED)
set_target_properties(qjs PROPERTIES IMPORTED_LOCATION "${CMAKE_CURRENT_LIST_DIR}/libfixture.so"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}")
''')
        for header, library in [(0, 0), (1, 0), (0, 1), (0, 0)]:
            with self.subTest(header=header, library=library):
                (self.root / "quickjs.h").write_text(f'''#define QJS_VERSION_MAJOR 0
#define QJS_VERSION_MINOR 18
#define QJS_VERSION_PATCH {header}
#define QJS_VERSION_SUFFIX ""
const char* JS_GetVersion();
''')
                subprocess.run([os.environ.get("CXX", "c++"), "-shared", "-fPIC", "-x", "c++", "-",
                                "-o", self.root / "libfixture.so"], check=True, text=True,
                               input=f'const char* JS_GetVersion() {{ return "0.18.{library}"; }}')
                mismatch = f"headers 0.18.{header}, library 0.18.{library}" if header or library else None
                self.configure(ROOT, "-DTONEFERRY_BUILD_TESTS=OFF", "-DTONEFERRY_GIT_HOOKS_CHECKED=ON",
                               "-DTONEFERRY_BUILD_QUICKJS_ADAPTER=ON", f"-Dqjs_DIR={self.root}", error=mismatch)


if __name__ == "__main__":
    unittest.main()
