"""Exercise CI routing, Debug check failures, report validation and dependency rules."""

from contextlib import chdir, redirect_stdout
from io import StringIO
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from check_ci_report import ACCEPTANCE, ARCH_PACKAGE_CASES, REQUIRED, summarize, verify
from check_runtime_dependencies import audit, check_phases
from check_docs import broken_links
from ci_scope import changes, plan, select_changes
import ci_tidy
from ci_warnings import regressions


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def docs_only(*args, **kwargs):
    return changes(*args, **kwargs) == []


def select_docs_only(event):
    return select_changes(event) == []


class ScopeTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(chdir(self.enterContext(tempfile.TemporaryDirectory())))
        git("init", "-q", "-b", "main")
        git("config", "user.email", "ci@example.invalid")
        git("config", "user.name", "CI")
        git("config", "commit.gpgsign", "false")
        Path("docs").mkdir()
        Path("src.cpp").write_text("source")
        git("add", ".")
        git("commit", "-qm", "base")
        self.base = git("rev-parse", "HEAD")
        git("switch", "-qc", "topic")

    def merge(self):
        git("add", ".")
        git("commit", "-qm", "change")
        head = git("rev-parse", "HEAD")
        git("switch", "-q", "main")
        git("merge", "--no-ff", "-qm", "merge", "topic")
        return head

    def test_docs_merge_and_fallbacks(self):
        Path("docs/说明.md").write_text("design")
        Path("README.md").write_text("overview")
        head = self.merge()
        git("clone", "-q", "--depth=2", Path.cwd().as_uri(), "shallow")
        with chdir("shallow"):
            self.assertTrue(docs_only(self.base, head))
            self.assertFalse(docs_only("", ""))
            self.assertFalse(docs_only(head, self.base))

    def test_documentation_paths_for_merge_and_push(self):
        for name in ("AGENTS.md", ".agents/skills/example/SKILL.md", "notes/spikes/a.md",
                     "docs/archive/review.md", "design/qa.md"):
            path = Path(name)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("guide")
        head = self.merge()
        git("clone", "-q", "--depth=2", Path.cwd().as_uri(), "shallow")
        with chdir("shallow"):
            tip = git("rev-parse", "HEAD")
            self.assertTrue(docs_only(self.base, head))
            self.assertTrue(docs_only(self.base, tip, push=True))
            self.assertFalse(docs_only(head, tip, push=True))
            self.assertFalse(docs_only(self.base, head, push=True))

    def test_push_must_cover_every_commit(self):
        Path("src.cpp").write_text("changed")
        git("commit", "-qam", "source")
        previous = git("rev-parse", "HEAD")
        Path("README.md").write_text("overview")
        git("add", ".")
        git("commit", "-qm", "docs")
        tip = git("rev-parse", "HEAD")
        self.assertTrue(docs_only(previous, tip, push=True))
        self.assertFalse(docs_only(self.base, tip, push=True))
        self.assertFalse(docs_only("0" * 40, tip, push=True))

    def test_force_push_or_incomplete_event_still_builds(self):
        Path("notes").mkdir()
        Path("notes/guide.md").write_text("guide")
        head = self.merge()
        event = {"GITHUB_EVENT_NAME": "push", "PUSH_BEFORE": self.base, "PUSH_AFTER": git("rev-parse", "HEAD")}
        self.assertFalse(select_docs_only(event))
        self.assertFalse(select_docs_only(dict(event, PUSH_FORCED="true")))
        self.assertTrue(select_docs_only(dict(event, PUSH_FORCED="false")))
        self.assertTrue(select_docs_only({"GITHUB_EVENT_NAME": "pull_request", "PR_BASE": self.base, "PR_HEAD": head}))
        self.assertFalse(select_docs_only({"GITHUB_EVENT_NAME": "workflow_dispatch"}))

    def test_symlink_with_markdown_suffix_still_builds(self):
        Path("docs/linked.md").symlink_to("../src.cpp")
        self.assertFalse(docs_only(self.base, self.merge()))

    def test_runtime_assets_still_build(self):
        Path("design/tokens").mkdir(parents=True)
        Path("design/tokens/toneferry-tokens.json").write_text("{}")
        self.assertFalse(docs_only(self.base, self.merge()))

    def test_source_renamed_to_doc_still_builds(self):
        Path("src.cpp").rename("docs/notes.md")
        self.assertFalse(docs_only(self.base, self.merge()))

    def test_mixed_pr_still_builds(self):
        Path("README.md").write_text("docs")
        Path("CMakeLists.txt").write_text("build")
        self.assertFalse(docs_only(self.base, self.merge()))

    def test_only_existing_implementation_changes_reduce_the_matrix(self):
        Path("src").mkdir()
        source = Path("src/implementation.cpp")
        source.write_text("initial")
        git("add", ".")
        git("commit", "-qm", "initial implementation")
        git("branch", "-f", "main", "HEAD")
        base = git("rev-parse", "HEAD")
        source.write_text("modified")
        Path("README.md").write_text("doc")
        head = self.merge()
        event = {"GITHUB_EVENT_NAME": "pull_request", "PR_BASE": base, "PR_HEAD": head}
        result = plan(event)
        self.assertFalse(result["docs_only"])
        self.assertEqual(result["tidy_files"], [str(source)])
        self.assertEqual({row["preset"] for row in result["matrix"]["include"]},
                         {"debug", "release", "asan", "gcc-debug"})
        for other in (dict(event, PR_HEAD="unknown"), {"GITHUB_EVENT_NAME": "schedule"},
                      {"GITHUB_EVENT_NAME": "workflow_dispatch"},
                      {"GITHUB_EVENT_NAME": "push", "PUSH_FORCED": "false",
                       "PUSH_BEFORE": base, "PUSH_AFTER": git("rev-parse", "HEAD")}):
            self.assertEqual(len(plan(other)["matrix"]["include"]), 5)
            self.assertEqual(plan(other)["tidy_files"], [])

    def test_new_source_and_module_require_full_coverage(self):
        Path("src").mkdir()
        Path("src/new.cpp").write_text("source")
        self.assertIsNone(changes(self.base, self.merge()))
        git("switch", "-qc", "module")
        base = git("rev-parse", "HEAD")
        Path("src/new.cpp").write_text("modified")
        Path("src/api.cppm").write_text("interface")
        git("add", ".")
        git("commit", "-qm", "module")
        head = git("rev-parse", "HEAD")
        git("switch", "-q", "main")
        git("merge", "--no-ff", "-qm", "merge", "module")
        self.assertIsNone(changes(base, head))


class LinkTests(unittest.TestCase):
    def test_local_paths_anchors_and_fenced_examples(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            source = root / "README.md"
            (root / "设计.md").write_text("## 1. Test 标题\n")
            source.write_text(
                "[ok](设计.md#1-test-标题) [web](https://example.org)\n"
                "```md\n[example](missing.md)\n```\n"
                "[missing](absent.md) [bad](设计.md#unknown) [external](../private)\n"
            )
            self.assertEqual(list(broken_links(root, source)),
                             [(5, "absent.md"), (5, "设计.md#unknown"), (5, "../private")])


class ReportTests(unittest.TestCase):
    def suite(self, profile):
        suite = ET.Element("testsuite")
        for name in sorted(REQUIRED[profile]):
            case = ET.SubElement(suite, "testcase", name=f"toneferry.{name}", status="run")
            if profile == "arch-release" and name in ARCH_PACKAGE_CASES:
                ET.SubElement(case, "system-out").text = "ToneFerry Arch package SHA-256: " + "a" * 64
        verify(suite, profile)
        return suite

    def test_required_cases_must_run_once_and_pass(self):
        for profile in REQUIRED:
            for issue in ("missing", "duplicate", "disabled", "skipped", "failure", "error"):
                with self.subTest(profile=profile, issue=issue):
                    suite = self.suite(profile)
                    if issue == "missing":
                        suite.remove(suite[0])
                    elif issue == "duplicate":
                        suite.append(suite[0])
                    elif issue == "disabled":
                        case = suite[0]
                        if profile in {"base", "full-desktop"}:
                            case = suite.find("testcase[@name='toneferry.core.host']")
                        case.set("status", "disabled")
                    else:
                        ET.SubElement(suite[0], issue)
                    with self.assertRaises(ValueError):
                        verify(suite, profile)

    def test_disabled_acceptance_in_standard_desktop(self):
        suite = self.suite("full-desktop")
        for name in ACCEPTANCE:
            case = suite.find(f"testcase[@name='toneferry.{name}']")
            case.set("status", "disabled")
        verify(suite, "full-desktop")
        ET.SubElement(suite, "testcase", name="toneferry.other", status="disabled")
        with self.assertRaises(ValueError):
            verify(suite, "full-desktop")

    def test_arch_acceptance_requires_one_matching_package_per_install_case(self):
        suite = self.suite("arch-release")
        digest = "a" * 64
        marker = "ToneFerry Arch package SHA-256: " + digest
        verify(suite, "arch-release", package_sha=digest)
        with self.assertRaisesRegex(ValueError, "package evidence"):
            verify(suite, "arch-release", package_sha="c" * 64)
        for name in ARCH_PACKAGE_CASES:
            output = suite.find(f"testcase[@name='toneferry.{name}']/system-out")
            for invalid in ("", marker + "x", marker + "\n" + marker, marker.replace(digest, "b" * 64)):
                with self.subTest(case=name, output=invalid), self.assertRaisesRegex(ValueError, "package evidence"):
                    output.text = invalid
                    verify(suite, "arch-release", package_sha=digest)
            output.text = marker
        for name in ("desktop.local_playback.queue_restart", "pipewire.fixed_route", "offline-acceptance"):
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, "missing:"):
                partial = self.suite("arch-release")
                partial.remove(partial.find(f"testcase[@name='toneferry.{name}']"))
                verify(partial, "arch-release", package_sha=digest)

    def test_installed_report_rejects_extra_case(self):
        suite = self.suite("installed")
        ET.SubElement(suite, "testcase", name="toneferry.other", status="run")
        with self.assertRaises(ValueError):
            verify(suite, "installed")

    def test_unlisted_tests_still_need_unique_names(self):
        suite = self.suite("base")
        case = ET.SubElement(suite, "testcase", status="run")
        with self.assertRaisesRegex(ValueError, "missing its name"):
            verify(suite, "base")
        case.set("name", "toneferry.other")
        verify(suite, "base")
        suite.append(case)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            verify(suite, "base")

    def test_failure_summary_is_bounded_and_omits_test_output(self):
        suite = self.suite("custom-uuid")
        for i in range(21):
            case = ET.SubElement(suite, "testcase", name=f"bad <tag> {i}", status="run")
            ET.SubElement(case, "failure").text = "private output"
        with tempfile.TemporaryDirectory() as tmp:
            report, summary = Path(tmp) / "case.xml", Path(tmp) / "summary"
            ET.ElementTree(suite).write(report)
            with patch.dict(os.environ, GITHUB_STEP_SUMMARY=str(summary)), redirect_stdout(StringIO()):
                self.assertEqual(summarize("custom-uuid", report, 8), 8)
            text = summary.read_text()
            self.assertIn("CTest exited with code 8", text)
            self.assertIn("failure: bad &lt;tag&gt;", text)
            self.assertIn("7 more issues", text)
            self.assertNotIn("private output", text)
            self.assertNotIn("<tag>", text)

    def test_invalid_or_incomplete_reports_fail_even_after_success(self):
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "case.xml"
            for content in ("", "<testsuite/>", "<testsuite>"):
                report.write_text(content)
                with patch.dict(os.environ, GITHUB_STEP_SUMMARY=""), redirect_stdout(StringIO()):
                    self.assertEqual(summarize("custom-uuid", report, 0), 1)

    def test_success_summary_includes_only_three_longest_tests_over_threshold(self):
        suite = self.suite("custom-uuid")
        for seconds in ("2", "8", "invalid", "0.5", "5", "3"):
            ET.SubElement(suite, "testcase", name=f"test-{seconds}", status="run", time=seconds)
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "case.xml"
            ET.ElementTree(suite).write(report)
            with patch.dict(os.environ, GITHUB_STEP_SUMMARY=""), redirect_stdout(StringIO()) as output:
                self.assertEqual(summarize("custom-uuid", report, 0), 0)
            self.assertEqual([line.split()[-1] for line in output.getvalue().splitlines()[1:]],
                             ["test-8", "test-5", "test-3"])


class IncrementalTests(unittest.TestCase):
    def test_only_confirmed_leaf_objects_qualify(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            build = root / "build"
            build.mkdir()
            source = root / "src/test.cpp"
            source.parent.mkdir()
            source.touch()
            db = [{"file": str(source), "directory": str(build), "output": str(build / "test.o")},
                  {"file": str(root / "tests/other.cpp"), "directory": str(build)}]
            candidates = '["src/test.cpp"]'
            rule = {"primary-output": "test.o"}
            scan = build / "test.o.ddi"
            deps = f"test.o: #deps 1, deps mtime 1 (VALID)\n    {source}\n"

            def select(records=deps):
                with patch("ci_tidy.subprocess.check_output", return_value=records), redirect_stdout(StringIO()):
                    return ci_tidy.selection(root, db, build, candidates)[1]

            self.assertEqual(select(), 2)
            scan.write_text(json.dumps({"version": 1, "rules": [rule]}))
            self.assertEqual(select(), 1)
            self.assertEqual(select(deps.replace("VALID", "STALE")), 2)
            self.assertEqual(select(deps + "\n" + deps.replace("test.o", "other.o")), 2)
            rule["provides"] = [{"logical-name": "Example"}]
            scan.write_text(json.dumps({"version": 1, "rules": [rule]}))
            self.assertEqual(select(), 2)
            scan.write_text("invalid")
            self.assertEqual(select(), 2)

    def test_warning_baseline_tracks_the_source_and_multiplicity(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "src/worker.cpp"
            source.parent.mkdir()
            source.write_text("\n    consume(value);\n")
            log, baseline = root / "tidy.log", root / "baseline.json"
            check = "bugprone-use-after-move"
            warning = f"{source}:2:5: warning: example [{check}]\n"
            baseline.write_text(json.dumps([[check, "src/worker.cpp", "consume(value);"]]))
            log.write_text(warning + warning.replace(check, "readability-magic-numbers"))
            self.assertEqual(list(regressions(log, root, baseline)), [])
            log.write_text(warning * 2)
            self.assertEqual(len(list(regressions(log, root, baseline))), 1)
            source.write_text("\n    another(value);\n")
            self.assertEqual(len(list(regressions(log, root, baseline))), 2)

    def test_tidy_coverage_matches_paths_not_only_counts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            log = root / "tidy.log"
            paths = ["src/a file.cpp", "tests/b.cpp", "build/generated.cpp"]
            database = [{"directory": str(root), "file": path} for path in paths + paths[:1]]
            pattern, _ = ci_tidy.source_filter(root, database)

            def coverage(files):
                log.write_text("".join(
                    f"[{i:2}/{len(files)}][1.2s] /bin/clang-tidy -quiet '{root / name}'\n"
                    for i, name in enumerate(files, 1)
                ))
                return ci_tidy.check_coverage(log, database, pattern)

            self.assertEqual(coverage(paths[:2]), (2, []))
            self.assertEqual(coverage([])[0], 0)
            for files, issue in (([], "missing"), (paths[:1] * 2, "duplicate"),
                                 (paths[1:], "unexpected")):
                with self.subTest(files=files):
                    self.assertIn(issue, " ".join(coverage(files)[1]))

    def test_zero_exit_with_no_completed_files_fails(self):
        with tempfile.TemporaryDirectory() as tmp, chdir(tmp):
            build = Path("build/debug")
            build.mkdir(parents=True)
            (build / "compile_commands.json").write_text(json.dumps([
                {"directory": str(Path.cwd()), "file": "src/example.cpp"}
            ]))
            with patch.dict(os.environ, GITHUB_STEP_SUMMARY="", GITHUB_EVENT_NAME="schedule"), \
                    patch("ci_tidy.subprocess.check_output", return_value=b"2"), \
                    patch("ci_tidy.subprocess.run", return_value=subprocess.CompletedProcess([], 0)), \
                    redirect_stdout(StringIO()):
                self.assertEqual(ci_tidy.main(), 1)
            metrics = json.loads((build / "ci-metrics.jsonl").read_text())
            self.assertEqual((metrics["files"], metrics["completed"], metrics["coverage_issues"]), (1, 0, 1))

    def test_tidy_exit_rejects_new_blocking_diagnostic(self):
        with tempfile.TemporaryDirectory() as tmp, chdir(tmp):
            root = Path.cwd()
            (root / "src").mkdir()
            source = root / "src/worker.cpp"
            source.write_text("consume(value);")
            build = root / "build/debug"
            build.mkdir(parents=True)
            (build / "compile_commands.json").write_text(json.dumps([
                {"directory": str(root), "file": str(source)}
            ]))

            def analyze(command, stdout, stderr):
                print(f"[1/1][0.3s] clang-tidy -quiet {source}", file=stdout)
                print(f"{source}:1:1: warning: moved [bugprone-use-after-move]", file=stdout)
                return subprocess.CompletedProcess(command, 0)

            with patch.dict(os.environ, GITHUB_STEP_SUMMARY="", GITHUB_EVENT_NAME="schedule"), \
                    patch("ci_tidy.subprocess.check_output", return_value=b"2"), \
                    patch("ci_tidy.subprocess.run", side_effect=analyze), redirect_stdout(StringIO()):
                self.assertEqual(ci_tidy.main(), 1)
            metrics = json.loads((build / "ci-metrics.jsonl").read_text())
            self.assertEqual((metrics["exit"], metrics["new_blocking"]), (1, 1))

    def test_timings_preserve_the_command_exit_code(self):
        tool = Path(__file__).resolve().parents[2] / "tools/ci_timing.py"
        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp) / "summary"
            env = dict(os.environ, GITHUB_STEP_SUMMARY=str(summary), GITHUB_SHA="revision", TONEFERRY_TOOLCHAIN_CACHE="miss")
            result = subprocess.run([sys.executable, tool, tmp, "build", sys.executable, "-c", "exit(9)"], env=env)
            self.assertEqual(result.returncode, 9)
            self.assertIn(f"{Path(tmp).name} / build", summary.read_text())
            row = json.loads((Path(tmp) / "ci-metrics.jsonl").read_text())
            self.assertEqual((row["revision"], row["exit"], row["phase"]), ("revision", 9, "build"))
            self.assertEqual(row["toolchain_cache"], "miss")
            self.assertGreaterEqual(row["seconds"], 0)


class DebugTests(unittest.TestCase):
    def test_tidy_limits_workers_by_cpu_and_memory(self):
        self.assertEqual(ci_tidy.worker_count(16, 32768), 4)
        self.assertEqual(ci_tidy.worker_count(2, 8192), 2)
        self.assertEqual(ci_tidy.worker_count(8, 5120), 2)
        self.assertEqual(ci_tidy.worker_count(8, 1024), 1)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            info = root / "meminfo"
            info.write_text("MemAvailable: 8388608 kB\n")
            (root / "memory.max").write_text("max")
            self.assertEqual(ci_tidy.available_memory(info, root), 8192)
            (root / "memory.max").write_text(str(4096 << 20))
            (root / "memory.current").write_text(str(1024 << 20))
            self.assertEqual(ci_tidy.available_memory(info, root), 3072)

    def test_tidy_handles_special_paths_and_empty_selection(self):
        root = Path("/tmp/a.b+(ci)")
        files = ["src/a.cppm", "src/a.cppm", "tests/b.cpp", "tools/c.cpp",
                 "build/debug/src/generated.cpp", "third_party/lib.cpp"]
        db = [{"directory": str(root), "file": name} for name in files]
        pattern, count = ci_tidy.source_filter(root, db)
        self.assertEqual(count, 3)
        self.assertRegex(str(root / "src/a.cppm"), pattern)
        self.assertNotRegex(str(root / "build/debug/src/generated.cpp"), pattern)
        with self.assertRaises(ValueError):
            ci_tidy.source_filter(root, db[-2:])

    def test_tidy_summary_uses_only_check_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "log"
            log.write_text("x:1: warning: private output [readability-example]\n" * 2)
            with patch.dict(os.environ, GITHUB_STEP_SUMMARY=""), redirect_stdout(StringIO()) as output:
                ci_tidy.summarize(log, 2, 3, 1)
            self.assertIn("failed (exit 2)", output.getvalue())
            self.assertIn("readability-example` (2)", output.getvalue())
            self.assertNotIn("private output", output.getvalue())

    def test_debug_failures_are_not_masked(self):
        script = Path(__file__).resolve().parents[2] / "scripts/ci_debug.sh"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "scripts").mkdir()
            (root / "build/debug").mkdir(parents=True)
            runner = root / "scripts/ci_debug.sh"
            shutil.copy(script, runner)
            (root / "tools").mkdir()
            for name in ("check_ci_report.py", "ci_tidy.py", "ci_timing.py", "ci_warnings.py", "ci_warnings.json"):
                shutil.copy(script.parents[1] / "tools" / name, root / "tools")
            (root / "build/debug/compile_commands.json").write_text(
                json.dumps([{"directory": str(root), "file": "src/a.cppm"}])
            )
            suite = ET.Element("testsuite")
            for name in REQUIRED["full-desktop"]:
                ET.SubElement(suite, "testcase", name=f"toneferry.{name}", status="run")
            ET.ElementTree(suite).write(root / "fixture.xml")
            ctest = root / "ctest"
            ctest.write_text('#!/bin/bash\nif [[ $TESTS == 0 ]]; then cp fixture.xml "${!#}"; fi\ntouch done\nexit "$TESTS"\n')
            tidy_tool = root / "run-clang-tidy"
            tidy_tool.write_text('#!/bin/sh\ntest -e done || exit 99\necho run-clang-tidy\necho "[1/1][0.2s] clang-tidy -quiet $PWD/src/a.cppm"\nexit "$TIDY"\n')
            ctest.chmod(0o755)
            tidy_tool.chmod(0o755)
            for tests, tidy in ((0, 0), (8, 0), (0, 2), (8, 2)):
                with self.subTest(tests=tests, tidy=tidy):
                    (root / "done").unlink(missing_ok=True)
                    env = dict(os.environ, PATH=f"{root}:{os.environ['PATH']}",
                               TESTS=str(tests), TIDY=str(tidy), GITHUB_STEP_SUMMARY="")
                    result = subprocess.run(["bash", runner], env=env, capture_output=True, text=True)
                    self.assertEqual(result.returncode, tests or tidy, result.stderr)
                    if tests:
                        self.assertFalse((root / "build/debug/ctest.xml").exists())
                        self.assertIn("JUnit report missing", result.stdout)
                    self.assertIn(f"CTest exit code {tests}, clang-tidy exit code {tidy}", result.stdout)
                    self.assertIn("run-clang-tidy", (root / "build/debug/clang-tidy.log").read_text())


class RuntimeTests(unittest.TestCase):
    def check(self, direct, indirect, allow=True, playback=None, program="toneferry_desktop", local_only=False):
        def inventory(path):
            return (direct, indirect) if path.name == program else ({"libc.so.6"}, set())

        with patch("check_runtime_dependencies.inspect", inventory), redirect_stdout(StringIO()):
            return audit(Path("bin"), playback, allow, local_only)

    @patch("check_runtime_dependencies.subprocess.check_output")
    def test_phase_inventory_requires_the_same_binary_and_all_samples(self, readelf):
        readelf.return_value = ("(NEEDED) Shared library: [libQt6Core.so.6]\n"
                                 "(NEEDED) Shared library: [libQt6Gui.so.6]\n")
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "toneferry_desktop"
            binary.write_bytes(b"desktop")
            inventory = Path(tmp) / "playback-libs.txt"
            inventory.write_text("libQt6Core.so.6\nlibQt6Gui.so.6\nlibcurl.so.4\n")
            phases = {name: ["libQt6Core.so.6", "libQt6Gui.so.6"] for name in
                      ("startup", "playing", "paused_seek", "track_change", "stopped", "restart")}
            phases["restart"].append("libcurl.so.4")
            evidence = {"desktop_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(), "phases": phases}
            report = inventory.with_suffix(".json")
            report.write_text(json.dumps(evidence))
            check_phases(binary, inventory)
            readelf.assert_called_once()
            self.assertEqual(readelf.call_args.args[0], ["readelf", "-d", binary])
            self.assertEqual(self.check(set(), set(), playback=inventory, local_only=True), 1)
            inventory.write_text("libQt6Core.so.6\n")
            with self.assertRaisesRegex(ValueError, "inventory differs"):
                check_phases(binary, inventory)
            del phases["restart"]
            report.write_text(json.dumps(evidence))
            with self.assertRaisesRegex(ValueError, "Incomplete"):
                check_phases(binary, inventory)
            binary.write_bytes(b"different")
            with self.assertRaisesRegex(ValueError, "different desktop"):
                check_phases(binary, inventory)

    def test_each_phase_requires_direct_libraries_even_with_the_same_union(self):
        direct = {"libQt6Core.so.6", "libQt6Widgets.so.6", "libpipewire-0.3.so.0", "libsqlite3.so.0",
                  "libstdc++.so.6"}
        mapped = ["libQt6Core.so.6.12.1", "libQt6Widgets.so.6", "libpipewire-0.3.so.0.1612.0",
                  "libsqlite3.so.3.55.0", "libstdc++.so.6.0.36"]
        with tempfile.TemporaryDirectory() as tmp, patch("check_runtime_dependencies.direct_dependencies",
                                                        return_value=direct):
            binary = Path(tmp) / "toneferry_desktop"
            binary.write_bytes(b"desktop")
            playback = Path(tmp) / "playback.txt"
            phases = {phase: mapped.copy() for phase in
                      ("startup", "playing", "paused_seek", "track_change", "stopped", "restart")}
            phases["playing"].append("libspa-journal.so")

            def verify():
                playback.write_text("\n".join(sorted(set().union(*phases.values()))) + "\n")
                playback.with_suffix(".json").write_text(json.dumps(
                    {"desktop_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(), "phases": phases}))
                check_phases(binary, playback)

            verify()
            for phase, names in phases.items():
                for lib in mapped:
                    with self.subTest(phase=phase, missing=lib):
                        phases[phase] = [name for name in names if name != lib]
                        with self.assertRaisesRegex(ValueError, f"Invalid library inventory for {phase}"):
                            verify()
                        phases[phase] = names
            for fake in ("libQt6Core.so.60", "libQt6Core.so.6.bad", "libQt6Core.so.6.", "/usr/lib/libQt6Core.so.6"):
                with self.subTest(fake=fake), self.assertRaisesRegex(ValueError, "inventory for startup"):
                    phases["startup"] = [fake, *mapped[1:]]
                    verify()
            for extra in ("", mapped[0], "/tmp/libextra.so"):
                with self.subTest(extra=extra), self.assertRaisesRegex(ValueError, "inventory for startup"):
                    phases["startup"] = [*mapped, extra]
                    verify()

    def test_local_only_rejects_network_dependencies_and_playback_modules(self):
        self.assertEqual(self.check({"libpipewire-0.3.so.0"}, {"libcrypto.so.4"}, local_only=True), 0)
        for library in ("libcurl.so.4", "libssh.so.4", "libssh2.so.1", "libnghttp2.so.14", "libsrt.so.1.5"):
            self.assertEqual(self.check(set(), {library}, local_only=True), 1)
        self.assertEqual(self.check({"libQt6Multimedia.so.6"}, {"libQt6Network.so.6"}, local_only=True), 1)
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "playback"
            report.write_text("libQt6Core.so.6\nlibzmq.so.5.2.5\n")
            self.assertEqual(self.check(set(), set(), playback=report, local_only=True), 1)

    def test_exception_is_limited_to_desktop_multimedia(self):
        multimedia = {"libQt6Multimedia.so.6"}
        network = {"libQt6Network.so.6"}
        self.assertEqual(self.check(multimedia, network), 0)
        self.assertEqual(self.check(multimedia, network, allow=False), 1)
        self.assertEqual(self.check(multimedia | network, set()), 1)
        self.assertEqual(self.check(set(), network), 1)
        self.assertEqual(self.check(multimedia, network, program="toneferry-db"), 1)
        self.assertEqual(self.check(multimedia, network | {"libnode.so.1"}), 1)
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "playback"
            report.write_text("libQt6Core.so.6.12.1\nlibQt6Network.so.6.12.1\n")
            self.assertEqual(self.check(multimedia, network, playback=report), 0)
            report.write_text("libQt6Core.so.6\nlibbun.so\n")
            self.assertEqual(self.check(multimedia, network, playback=report), 1)
            report.write_text("")
            with self.assertRaises(ValueError):
                self.check(multimedia, network, playback=report)


if __name__ == "__main__":
    unittest.main()
