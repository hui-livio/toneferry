"""Check first-party C++ module names and documented non-module boundaries."""

from itertools import chain
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
OWNED = ("assets", "cmake", "include", "plugins", "scripts", "src", "tests", "tools")
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx"}
# Path -> reason a named module cannot serve this consumer (for example, a C ABI).
EXCEPTIONS = {}

MODULE_UNIT_SUFFIXES = {".cpp", ".cppm"}
MODULE_REFERENCE = re.compile(
    r"^[ \t]*(?:export[ \t]+)?(?:module|import)[ \t]+((?:ToneFerry|toneferry)\.[\w.:]+|:[\w]+)[ \t]*;",
    re.MULTILINE,
)
MODULE_NAME = re.compile(r"(?:ToneFerry(?:\.[A-Z][A-Za-z0-9]*)+(?::[A-Z][A-Za-z0-9]*)?|:[A-Z][A-Za-z0-9]*)")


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

    def test_project_module_names_and_partitions_use_pascal_case(self):
        invalid = []
        for directory in ("src", "tests", "tools"):
            for unit in (ROOT / directory).rglob("*"):
                if not unit.is_file() or unit.suffix not in MODULE_UNIT_SUFFIXES:
                    continue
                for name in MODULE_REFERENCE.findall(unit.read_text(encoding="utf-8")):
                    if MODULE_NAME.fullmatch(name) is None:
                        invalid.append(f"{unit.relative_to(ROOT)}: {name}")
        self.assertFalse(invalid, "\n".join(sorted(invalid)))


if __name__ == "__main__":
    unittest.main()
