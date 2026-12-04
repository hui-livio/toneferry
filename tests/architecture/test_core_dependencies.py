"""Exercise the dependency gate with graphs produced by CMake itself."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECKER = Path(__file__).resolve().parents[2] / "tools/check_core_dependencies.py"
EXPORTER = CHECKER.parents[1] / "cmake/tone_ferry_dependency_audit.cmake"
FIXTURE = """
cmake_minimum_required(VERSION 4.5)
project(BoundaryFixture LANGUAGES CXX)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/plugin.cpp" "// Target graph fixture.\n")
add_library(toneferry_core_plugin STATIC "${CMAKE_CURRENT_BINARY_DIR}/plugin.cpp")
foreach(name domain audio application test_host)
    add_library(toneferry_core_${name} INTERFACE)
endforeach()
add_library(toneferry::domain ALIAS toneferry_core_domain)
target_link_libraries(toneferry_core_audio INTERFACE toneferry::domain)
target_link_libraries(toneferry_core_application INTERFACE toneferry_core_audio)
target_link_libraries(toneferry_core_plugin PUBLIC toneferry_core_audio)
target_link_libraries(toneferry_core_test_host INTERFACE toneferry_core_application)
add_library(adapter INTERFACE)
add_library(Qt6::Widgets INTERFACE IMPORTED)
target_link_libraries(adapter INTERFACE Qt6::Widgets)
"""


class CoreDependencyCheck(unittest.TestCase):
    def check_graph(self, links, config="Debug", subdir=None, multi=False, siblings=None, generator="Ninja",
                    reconfigure=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build"
            build.mkdir()
            if subdir is not None:
                (root / "component").mkdir()
                (root / "component/CMakeLists.txt").write_text(subdir, encoding="utf-8")
            for directory, content in (siblings or {}).items():
                (root / directory).mkdir()
                (root / directory / "CMakeLists.txt").write_text(content, encoding="utf-8")
            def write_project(link_rules):
                (root / "CMakeLists.txt").write_text(
                    f'{FIXTURE}{link_rules}\ninclude("{EXPORTER.as_posix()}")\ntoneferry_export_dependency_metadata()\n',
                    encoding="utf-8",
                )

            write_project(links)
            configure = ["cmake", "-S", root, "-B", build]
            configure += ["-G", "Ninja Multi-Config"] if multi else ["-G", generator, f"-DCMAKE_BUILD_TYPE={config}"]
            trace = ["--trace-expand", "--trace-format=json-v1", f"--trace-redirect={build}/core-audit-trace.jsonl"]
            subprocess.run(configure + trace, check=True, capture_output=True, text=True)

            def run_check(name):
                extra = ["--config", name] if multi else []
                return subprocess.run([sys.executable, CHECKER, build, *extra], capture_output=True, text=True)

            if reconfigure is not None:
                write_project(reconfigure)
                subprocess.run(configure, check=True, capture_output=True, text=True)
                stale = run_check(config)
                subprocess.run(configure + trace, check=True, capture_output=True, text=True)
                return stale, run_check(config)
            if multi:
                return run_check("Debug"), run_check("Release")
            return run_check(config)

    def test_adapter_outside_core_can_use_widgets(self):
        result = self.check_graph("add_library(toneferry_sample_preview INTERFACE)\n"
                                  "target_link_libraries(toneferry_sample_preview INTERFACE adapter)")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_reports_transitive_dependency_through_helper(self):
        result = self.check_graph("target_link_libraries(toneferry_core_plugin PRIVATE adapter)")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> adapter -> Qt6::Widgets", result.stderr)

    def test_reports_reversed_domain_dependency(self):
        result = self.check_graph("add_library(toneferry_core_data INTERFACE)\n"
                                  "target_link_libraries(toneferry_core_domain INTERFACE toneferry_core_data)")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_domain -> toneferry_core_data", result.stderr)

    def test_detects_external_library_without_cmake_namespace(self):
        result = self.check_graph("target_link_libraries(toneferry_core_audio INTERFACE sqlite3)")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_audio -> sqlite3", result.stderr)

    def test_alias_of_ui_target_is_checked(self):
        result = self.check_graph("add_library(view INTERFACE)\n"
                                  "add_library(toneferry::ui_widgets ALIAS view)\n"
                                  "target_link_libraries(toneferry_core_application INTERFACE toneferry::ui_widgets)")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_application -> view", result.stderr)

    def test_imported_library_uses_active_configuration(self):
        links = """
add_library(storage_backend UNKNOWN IMPORTED)
set_target_properties(storage_backend PROPERTIES IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
    IMPORTED_LOCATION_DEBUG "/fixture/libharmless.so"
    IMPORTED_LOCATION_RELEASE "/fixture/libsqlite3.so")
target_link_libraries(toneferry_core_plugin PRIVATE storage_backend)
"""
        good = self.check_graph(links, "Debug")
        self.assertEqual(good.returncode, 0, good.stderr)
        bad = self.check_graph(links, "Release")
        self.assertEqual(bad.returncode, 1, bad.stderr)
        self.assertIn("storage_backend -> /fixture/libsqlite3.so", bad.stderr)

    def test_order_only_and_link_to_same_target(self):
        order = """
add_library(toneferry_platform_helper STATIC "${CMAKE_CURRENT_BINARY_DIR}/plugin.cpp")
add_dependencies(toneferry_core_plugin toneferry_platform_helper)
"""
        good = self.check_graph(order)
        self.assertEqual(good.returncode, 0, good.stderr)
        bad = self.check_graph(order + "target_link_libraries(toneferry_core_plugin PRIVATE toneferry_platform_helper)")
        self.assertEqual(bad.returncode, 1, bad.stderr)
        self.assertIn("toneferry_core_plugin -> toneferry_platform_helper", bad.stderr)

    def test_order_only_codegen_executable(self):
        result = self.check_graph("""
add_executable(toneferry_platform_codegen "${CMAKE_CURRENT_BINARY_DIR}/plugin.cpp")
add_dependencies(toneferry_core_plugin toneferry_platform_codegen)
""")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_pkg_config_dbus_dependency(self):
        result = self.check_graph("""
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/dbus-1.pc"
     "Name: dbus-1\nDescription: dependency audit fixture\nVersion: 1.0\nLibs: -ldbus-1\n")
set(ENV{PKG_CONFIG_PATH} "${CMAKE_CURRENT_BINARY_DIR}")
find_package(PkgConfig REQUIRED)
pkg_check_modules(native_bus REQUIRED IMPORTED_TARGET dbus-1)
target_link_libraries(toneferry_core_plugin PRIVATE PkgConfig::native_bus)
""")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> PkgConfig::native_bus -> ", result.stderr)
        self.assertIn("dbus-1", result.stderr)

    def test_native_dbus(self):
        for library in ("dbus-1", "-ldbus-1", "/usr/lib/libdbus-1.so.3"):
            with self.subTest(library=library):
                result = self.check_graph(f"target_link_libraries(toneferry_core_plugin PRIVATE {library})")
                self.assertEqual(result.returncode, 1, result.stderr)

    def test_subdirectory_import_and_order_only_helper(self):
        links = "add_subdirectory(component)\ntarget_link_libraries(toneferry_core_plugin PRIVATE helper)"
        subdir = """
add_library(helper STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
add_executable(toneferry_platform_codegen "${CMAKE_BINARY_DIR}/plugin.cpp")
add_dependencies(helper toneferry_platform_codegen)
"""
        good = self.check_graph(links, subdir=subdir)
        self.assertEqual(good.returncode, 0, good.stderr)
        bad = self.check_graph(links, subdir=subdir + """
add_library(storage_backend UNKNOWN IMPORTED)
set_property(TARGET storage_backend PROPERTY IMPORTED_LOCATION "/fixture/libsqlite3.so")
target_link_libraries(helper PRIVATE storage_backend)
""")
        self.assertEqual(bad.returncode, 1, bad.stderr)
        self.assertIn("storage_backend -> /fixture/libsqlite3.so", bad.stderr)
        self.assertNotIn("platform_codegen", bad.stderr)

    def test_consumer_link_options(self):
        result = self.check_graph("target_link_options(toneferry_core_plugin INTERFACE -lsqlite3)")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> -lsqlite3", result.stderr)

    def test_library_options_split_across_command_fragments(self):
        for option in ("SHELL:-l sqlite3", "SHELL:-Xlinker -l -Xlinker sqlite3",
                       "LINKER:--library=sqlite3", "LINKER:--library,sqlite3",
                       "LINKER:-l:libsqlite3.so"):
            with self.subTest(option=option):
                result = self.check_graph(f'target_link_options(toneferry_core_plugin INTERFACE "{option}")')
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> ", result.stderr)
                self.assertIn("sqlite3", result.stderr)

    def test_non_library_option_operands_are_ignored(self):
        result = self.check_graph('target_link_options(toneferry_core_plugin INTERFACE '
                                  '"SHELL:-Xlinker --version-script -Xlinker /fixture/libsqlite3.so" '
                                  '"SHELL:-L /fixture/libsqlite3.so" "LINKER:--exclude-libs,libsqlite3.a")')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_link_map_output_is_not_a_library(self):
        result = self.check_graph('target_link_options(toneferry_core_plugin INTERFACE '
                                  '"LINKER:-Map,libsqlite3.so" "LINKER:-l,sqlite3")')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> -lsqlite3", result.stderr)
        self.assertNotIn("toneferry_core_plugin -> libsqlite3.so", result.stderr)

    def test_project_boundaries_apply_to_native_library_names(self):
        cases = (
            ("plugin", "-ltoneferry_platform_archive"),
            ("plugin", "-l:libtoneferry_ui_archive.a"),
            ("domain", "/fixture/libtoneferry_core_audio.a"),
        )
        for root, library in cases:
            with self.subTest(root=root, library=library):
                result = self.check_graph(
                    f'target_link_libraries(toneferry_core_{root} INTERFACE "{library}")')
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(f"toneferry_core_{root} -> ", result.stderr)

    def test_library_injected_only_into_probe(self):
        base = 'add_library(toneferry_platform_extra STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")\n'
        for owner in ("toneferry_core_plugin", "helper"):
            with self.subTest(owner=owner):
                links = base
                if owner == "helper":
                    links += "add_library(helper INTERFACE)\ntarget_link_libraries(toneferry_core_plugin INTERFACE helper)\n"
                links += f"set_property(TARGET {owner} PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT toneferry_platform_extra)"
                result = self.check_graph(links)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> toneferry_platform_extra", result.stderr)

    def test_consumer_injection_follows_transitive_target_edges(self):
        result = self.check_graph("""
add_library(toneferry_platform_extra STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
add_library(injected INTERFACE)
target_link_libraries(injected INTERFACE toneferry_platform_extra)
set_property(TARGET toneferry_core_plugin PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT injected)
""")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> injected -> toneferry_platform_extra", result.stderr)

    def test_ordered_and_injected_direct_library(self):
        result = self.check_graph("""
add_library(toneferry_platform_helper STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
add_library(bundle INTERFACE)
set_property(TARGET bundle PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT toneferry_platform_helper)
add_dependencies(toneferry_core_plugin toneferry_platform_helper)
target_link_libraries(toneferry_core_plugin PRIVATE bundle)
""")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_platform_helper", result.stderr)

    def test_unused_release_only_import_allows_debug(self):
        result = self.check_graph("""
add_library(optional_backend UNKNOWN IMPORTED)
set_target_properties(optional_backend PROPERTIES IMPORTED_CONFIGURATIONS Release
    IMPORTED_LOCATION_RELEASE "/fixture/liboptional.so" MAP_IMPORTED_CONFIG_DEBUG Debug)
""")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_multi_config_does_not_mix_link_edges(self):
        debug, release = self.check_graph(
            'target_link_libraries(toneferry_core_plugin PRIVATE "$<$<CONFIG:Release>:sqlite3>")', multi=True)
        self.assertEqual(debug.returncode, 0, debug.stderr)
        self.assertEqual(release.returncode, 1, release.stderr)
        self.assertIn("toneferry_core_plugin -> sqlite3", release.stderr)

    def test_response_files(self):
        for flag in ("@outer.rsp", "LINKER:@outer.rsp"):
            with self.subTest(flag=flag):
                result = self.check_graph(f"""
file(WRITE "${{CMAKE_BINARY_DIR}}/outer.rsp" "@'inner file.rsp'")
file(WRITE "${{CMAKE_BINARY_DIR}}/inner file.rsp" "-l sqlite3")
target_link_options(toneferry_core_plugin INTERFACE "{flag}")
""")
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> -lsqlite3", result.stderr)

    def test_response_file_uses_actual_shared_library_link_directory(self):
        for generator in ("Unix Makefiles", "Ninja"):
            with self.subTest(generator=generator):
                subdir = """
add_library(helper SHARED "${CMAKE_BINARY_DIR}/plugin.cpp")
target_link_options(helper PRIVATE "LINKER:@opts.rsp")
"""
                cwd = "${CMAKE_CURRENT_BINARY_DIR}" if generator == "Unix Makefiles" else "${CMAKE_BINARY_DIR}"
                subdir += f'file(WRITE "{cwd}/opts.rsp" "-lsqlite3")'
                result = self.check_graph("add_subdirectory(component)\ntarget_link_libraries(toneferry_core_plugin PRIVATE helper)",
                                          subdir=subdir, generator=generator)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> helper -> -lsqlite3", result.stderr)

    def test_unavailable_or_recursive_response_is_incomplete(self):
        for content in (None, "@opts.rsp"):
            with self.subTest(content=content):
                setup = '' if content is None else f'file(WRITE "${{CMAKE_BINARY_DIR}}/opts.rsp" "{content}")\n'
                result = self.check_graph(setup + 'target_link_options(toneferry_core_plugin INTERFACE "LINKER:@opts.rsp")')
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("opts.rsp", result.stderr)

    def test_artifact_identifies_target_even_with_custom_output_name(self):
        result = self.check_graph("""
add_library(toneferry_platform_extra STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
set_target_properties(toneferry_platform_extra PROPERTIES OUTPUT_NAME "ordinary name")
target_link_options(toneferry_core_plugin INTERFACE "$<TARGET_FILE:toneferry_platform_extra>")
""")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("toneferry_core_plugin -> toneferry_platform_extra", result.stderr)

    def test_native_library_search_identifies_renamed_target(self):
        setup = """
add_library(toneferry_platform_native STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
set_target_properties(toneferry_platform_native PROPERTIES OUTPUT_NAME backend
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/native libraries")
add_dependencies(toneferry_core_plugin toneferry_platform_native)
"""
        for library, search in (
            ('-lbackend', 'target_link_directories(toneferry_core_plugin INTERFACE "${CMAKE_BINARY_DIR}/native libraries")'),
            ('-l:libbackend.a', 'target_link_options(toneferry_core_plugin INTERFACE '
                                '"LINKER:--library-path,${CMAKE_BINARY_DIR}/native libraries")'),
        ):
            with self.subTest(library=library):
                result = self.check_graph(setup + search + '\n' +
                                          f'target_link_libraries(toneferry_core_plugin PRIVATE "{library}")')
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> toneferry_platform_native", result.stderr)

    def test_native_library_search_respects_directory_and_linkage_order(self):
        setup = """
add_library(toneferry_platform_native STATIC "${CMAKE_BINARY_DIR}/plugin.cpp")
set_target_properties(toneferry_platform_native PROPERTIES OUTPUT_NAME backend)
add_library(allowed_backend SHARED "${CMAKE_BINARY_DIR}/plugin.cpp")
set_target_properties(allowed_backend PROPERTIES OUTPUT_NAME backend)
target_link_directories(toneferry_core_plugin INTERFACE "${CMAKE_BINARY_DIR}")
target_link_libraries(toneferry_core_plugin PRIVATE -lbackend)
"""
        dynamic = self.check_graph(setup)
        self.assertEqual(dynamic.returncode, 0, dynamic.stderr)
        static = self.check_graph(setup + 'target_link_options(toneferry_core_plugin INTERFACE "LINKER:-Bstatic")')
        self.assertEqual(static.returncode, 1, static.stderr)
        self.assertIn("toneferry_core_plugin -> toneferry_platform_native", static.stderr)

        shadowed = self.check_graph(setup + """
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/first")
file(WRITE "${CMAKE_BINARY_DIR}/first/libbackend.a" "")
target_link_directories(toneferry_core_plugin BEFORE INTERFACE "${CMAKE_BINARY_DIR}/first")
""")
        self.assertEqual(shadowed.returncode, 0, shadowed.stderr)

    def test_directory_local_alias_belongs_to_one_import(self):
        dirs = {
            "a": "add_library(loc INTERFACE IMPORTED)\nadd_library(toneferry::ui_widget ALIAS loc)\n"
                 "add_library(wrapA INTERFACE)\ntarget_link_libraries(wrapA INTERFACE toneferry::ui_widget)",
            "b": "add_library(loc INTERFACE IMPORTED)\nadd_library(wrapB INTERFACE)\n"
                 "target_link_libraries(wrapB INTERFACE loc)",
        }
        for wrapper, code in (("wrapA", 1), ("wrapB", 0)):
            with self.subTest(wrapper=wrapper):
                result = self.check_graph(f"add_subdirectory(a)\nadd_subdirectory(b)\n"
                                          f"target_link_libraries(toneferry_core_plugin PRIVATE {wrapper})", siblings=dirs)
                self.assertEqual(result.returncode, code, result.stderr)
                if code:
                    self.assertIn("wrapA -> loc", result.stderr)

    def test_absolute_source_directory_preserves_local_alias_scope(self):
        component = """
add_library(loc INTERFACE IMPORTED)
add_library(toneferry::ui_widget ALIAS loc)
add_library(wrapper INTERFACE)
target_link_libraries(wrapper INTERFACE toneferry::ui_widget)
"""
        for binary_dir in ('', ' ""', ' "${CMAKE_CURRENT_BINARY_DIR}/custom"'):
            with self.subTest(binary_dir=binary_dir):
                result = self.check_graph(f'add_subdirectory("${{CMAKE_CURRENT_SOURCE_DIR}}/component"{binary_dir})\n'
                                          'target_link_libraries(toneferry_core_plugin PRIVATE wrapper)', subdir=component)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("toneferry_core_plugin -> wrapper -> loc", result.stderr)

    def test_plain_reconfigure_invalidates_previous_trace(self):
        links = """
add_library(ordinary INTERFACE)
target_link_libraries(toneferry_core_plugin PRIVATE ordinary)
"""
        stale, fresh = self.check_graph(links, reconfigure=links + "add_library(toneferry::ui_widget ALIAS ordinary)\n")
        self.assertEqual(stale.returncode, 2, stale.stderr)
        self.assertIn("trace", stale.stderr)
        self.assertEqual(fresh.returncode, 1, fresh.stderr)
        self.assertIn("toneferry_core_plugin -> ordinary", fresh.stderr)

    def test_missing_audit_data_is_an_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run([sys.executable, CHECKER, tmp], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn("configure", result.stderr)


if __name__ == "__main__":
    unittest.main()
