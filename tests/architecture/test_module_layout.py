"""Check first-party C++ module names and documented non-module boundaries."""

from itertools import chain
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
OWNED = ("assets", "cmake", "include", "plugins", "scripts", "src", "tests", "tools")
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx"}
# Path -> reason a named module cannot serve this consumer (for example, a C ABI).
EXCEPTIONS = {
    "src/ui/desktop/view/local_playback_view.hpp": (
        "GCC cannot serialize Qt 6.12 widget declarations with TU-local dependencies into a BMI. "
        "Only Qt view units include this private declaration; public APIs and ViewModels remain named modules."
    ),
}

MODULE_UNIT_SUFFIXES = {".cpp", ".cppm"}
MODULE_REFERENCE = re.compile(
    r"^[ \t]*(?:export[ \t]+)?(?:module|import)[ \t]+((?:ToneFerry|toneferry)\.[\w.:]+|:[\w]+)[ \t]*;",
    re.MULTILINE,
)
MODULE_NAME = re.compile(r"(?:ToneFerry(?:\.[A-Z][A-Za-z0-9]*)+(?::[A-Z][A-Za-z0-9]*)?|:[A-Z][A-Za-z0-9]*)")

TEXT_REFERENCE = re.compile(
    r'^[ \t]*(?:#[ \t]*include[ \t]*|(?:export[ \t]+)?import[ \t]+)[<"]([^>"\n]+)[>"]', re.MULTILINE,
)
QT_PATH_COMPONENT = re.compile(r"^(?:Qt|FluentQt|Q[A-Z])")


def desktop_widget_dependencies(unit: Path, source: str, desktop: Path) -> list[str]:
    """Report direct imports or textual references from a desktop non-view module to widget code."""
    view = (desktop / "view").resolve()
    view_modules = {"ToneFerry.UI.Desktop.LocalPlayback", "ToneFerry.UI.Desktop"}
    forbidden = [name for name in MODULE_REFERENCE.findall(source) if name.split(":", 1)[0] in view_modules]
    for ref in TEXT_REFERENCE.findall(source):
        header = Path(ref)
        from_view_search_path = (view / header).resolve()
        if any(QT_PATH_COMPONENT.match(part) for part in header.parts) or any(
            (root / header).resolve().is_relative_to(view) for root in (unit.parent, desktop, ROOT)
        ) or (from_view_search_path.is_relative_to(view) and from_view_search_path.is_file()):
            forbidden.append(ref)
    return forbidden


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

    def test_production_cpp_units_stay_within_the_line_budget(self):
        oversized = []
        for unit in (ROOT / "src").rglob("*"):
            if not unit.is_file() or unit.suffix not in MODULE_UNIT_SUFFIXES | HEADER_SUFFIXES:
                continue
            line_count = len(unit.read_text(encoding="utf-8").splitlines())
            if line_count > 1000:
                oversized.append(f"{unit.relative_to(ROOT)}: {line_count} lines (limit 1000)")
        self.assertFalse(oversized, "\n".join(sorted(oversized)))

    def test_desktop_view_models_and_services_do_not_import_widgets(self):
        desktop = ROOT / "src/ui/desktop"
        for layer in ("view_model", "services"):
            for unit in (desktop / layer).rglob("*"):
                if not unit.is_file() or unit.suffix not in MODULE_UNIT_SUFFIXES | HEADER_SUFFIXES:
                    continue
                source = unit.read_text(encoding="utf-8")
                with self.subTest(unit=unit.relative_to(ROOT)):
                    self.assertFalse(desktop_widget_dependencies(unit, source, desktop), "Qt/Fluent-Qt belong to view or app")

    def test_desktop_view_dependency_guard_resolves_textual_paths(self):
        desktop = ROOT / "src/ui/desktop"
        for layer in ("view_model", "services"):
            unit = desktop / layer / "example.cppm"
            for statement in (
                '#include "../view/local_playback_view.hpp"',
                '#include "../view/../view/local_playback_view.hpp"',
                '#include <view/local_playback_view.hpp>',
                '#include "local_playback_view.hpp"',
                'import "../view/local_playback_view.hpp";',
                'import <QtWidgets/QWidget>;',
                'import ToneFerry.UI.Desktop.LocalPlayback;',
            ):
                with self.subTest(layer=layer, statement=statement):
                    self.assertTrue(desktop_widget_dependencies(unit, statement, desktop))
            self.assertFalse(desktop_widget_dependencies(
                unit, 'import ToneFerry.UI.Desktop.PlaybackService;\n#include <vector>', desktop,
            ))


if __name__ == "__main__":
    unittest.main()
