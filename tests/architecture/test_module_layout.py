"""Allow a first-party C/C++ header only for a documented non-module boundary."""

from itertools import chain
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
OWNED = ("assets", "cmake", "include", "plugins", "scripts", "src", "tests", "tools")
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx"}
# Path -> reason a named module cannot serve this consumer (for example, a C ABI).
EXCEPTIONS = {}


class ModuleLayout(unittest.TestCase):
    def test_owned_headers_have_an_explicit_exception(self):
        roots = ((ROOT / directory).rglob("*") for directory in OWNED)
        headers = {
            path.relative_to(ROOT).as_posix()
            for path in chain(ROOT.iterdir(), *roots)
            if path.is_file() and Path(path.name.removesuffix(".in")).suffix.lower() in HEADER_SUFFIXES
        }
        self.assertSetEqual(headers, set(EXCEPTIONS), "Use a .cppm interface, or document the boundary here")
        self.assertTrue(all(reason.strip() for reason in EXCEPTIONS.values()))


if __name__ == "__main__":
    unittest.main()
