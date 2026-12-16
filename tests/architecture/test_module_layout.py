"""Check first-party C++ module names and documented non-module boundaries."""

from itertools import chain
from pathlib import Path
import re
import unittest
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
OWNED = ("assets", "cmake", "include", "plugins", "scripts", "src", "tests", "tools")
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx", ".inl", ".inc"}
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
    """Components may use widgets, but not business routes. Models and services may use neither."""
    page = unit.is_relative_to(desktop / "view")
    ui_layer = unit.is_relative_to(desktop / "component") or page
    layers = ("app", "view") if ui_layer else ("app", "view", "component")
    roots = [(desktop / layer).resolve() for layer in layers]
    forbidden_modules = set()
    for root in roots:
        for interface in root.rglob("*.cppm"):
            if interface == unit.with_suffix(".cppm"):
                continue
            declarations = re.findall(r"^\s*(?:export\s+)?module\s+([\w.]+)", interface.read_text(encoding="utf-8"), re.M)
            forbidden_modules.update(declarations)
    forbidden = [name for name in MODULE_REFERENCE.findall(source) if name.split(":", 1)[0] in forbidden_modules]
    for ref in TEXT_REFERENCE.findall(source):
        header = Path(ref)
        if not ui_layer and any(QT_PATH_COMPONENT.match(part) for part in header.parts):
            forbidden.append(ref)
            continue
        if any((base / header).resolve().is_relative_to(root)
               for base in (unit.parent, desktop, ROOT) for root in roots if not base.is_relative_to(root)) or any(
            (root / header).resolve().is_relative_to(root) and (root / header).is_file() for root in roots
        ):
            forbidden.append(ref)
    return forbidden


class ModuleLayout(unittest.TestCase):
    def test_owned_interfaces_are_modules(self):
        roots = ((ROOT / directory).rglob("*") for directory in OWNED)
        headers = {
            path.relative_to(ROOT).as_posix()
            for path in chain(ROOT.iterdir(), *roots)
            if path.is_file() and Path(path.name.removesuffix(".in")).suffix.lower() in HEADER_SUFFIXES
        }
        self.assertFalse(headers, f"Use .cppm interfaces instead of owned headers: {sorted(headers)}")

    def test_no_textual_implementation_includes(self):
        for unit in (ROOT / "src").rglob("*"):
            if unit.suffix in MODULE_UNIT_SUFFIXES:
                for ref in TEXT_REFERENCE.findall(unit.read_text(encoding="utf-8")):
                    self.assertNotIn(Path(ref).suffix, MODULE_UNIT_SUFFIXES, f"{unit}: {ref}")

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

    def test_desktop_dependency_direction(self):
        desktop = ROOT / "src/ui/desktop"
        for layer in ("view_model", "services", "component", "view"):
            for unit in (desktop / layer).rglob("*"):
                if not unit.is_file() or unit.suffix not in MODULE_UNIT_SUFFIXES | HEADER_SUFFIXES:
                    continue
                source = unit.read_text(encoding="utf-8")
                with self.subTest(unit=unit.relative_to(ROOT)):
                    self.assertEqual(desktop_widget_dependencies(unit, source, desktop), [])

    def test_components_cannot_reach_nested_routes(self):
        with TemporaryDirectory() as directory:
            desktop = Path(directory)
            page = desktop / "view/search/results.cppm"
            page.parent.mkdir(parents=True)
            page.write_text("export module ToneFerry.UI.Desktop.Results;", encoding="utf-8")
            component = desktop / "component/button.cpp"
            self.assertEqual(desktop_widget_dependencies(
                component, "import ToneFerry.UI.Desktop.Results;", desktop,
            ), ["ToneFerry.UI.Desktop.Results"])
            self.assertFalse(desktop_widget_dependencies(component, "#include <QWidget>", desktop))
            other = desktop / "view/home.cpp"
            self.assertEqual(desktop_widget_dependencies(
                other, "import ToneFerry.UI.Desktop.Results;", desktop,
            ), ["ToneFerry.UI.Desktop.Results"])
            self.assertFalse(desktop_widget_dependencies(
                page.with_suffix(".cpp"), "module ToneFerry.UI.Desktop.Results;", desktop,
            ))

    def test_desktop_view_dependency_guard_resolves_textual_paths(self):
        desktop = ROOT / "src/ui/desktop"
        for layer in ("view_model", "services"):
            unit = desktop / layer / "example.cppm"
            for statement in (
                '#include "../view/playback_settings.cppm"',
                '#include "../view/../view/playback_settings.cppm"',
                '#include <view/playback_settings.cppm>',
                '#include "playback_settings.cppm"',
                'import "../view/playback_settings.cppm";',
                'import <QtWidgets/QWidget>;',
                'import ToneFerry.UI.Desktop.LocalPlayback;',
                'import ToneFerry.UI.Desktop.SettingsPage;',
                'import ToneFerry.UI.Desktop.ViewTypes;',
                'import ToneFerry.UI.Desktop.PlaybackBar;',
                '#include "../component/view_support.cppm"',
            ):
                with self.subTest(layer=layer, statement=statement):
                    self.assertTrue(desktop_widget_dependencies(unit, statement, desktop))
            self.assertFalse(desktop_widget_dependencies(
                unit, 'import ToneFerry.UI.Desktop.PlaybackService;\n#include <vector>', desktop,
            ))


if __name__ == "__main__":
    unittest.main()
