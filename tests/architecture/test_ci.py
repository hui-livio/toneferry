"""Exercise CI routing, Debug check failures, report validation and dependency rules."""

from contextlib import chdir, redirect_stdout
from io import StringIO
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
from check_ci_report import ACCEPTANCE, REQUIRED, summarize, verify
from check_runtime_dependencies import audit
from check_docs import broken_links
from ci_scope import docs_only, select_docs_only
import ci_tidy


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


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
            ET.SubElement(suite, "testcase", name=f"toneferry.{name}", status="run")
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
            for name in ("check_ci_report.py", "ci_tidy.py"):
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
            tidy_tool.write_text('#!/bin/sh\ntest -e done || exit 99\necho run-clang-tidy\nexit "$TIDY"\n')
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
    def check(self, direct, indirect, allow=True, playback=None, program="toneferry_desktop"):
        def inventory(path):
            return (direct, indirect) if path.name == program else ({"libc.so.6"}, set())

        with patch("check_runtime_dependencies.inspect", inventory), redirect_stdout(StringIO()):
            return audit(Path("bin"), playback, allow)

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
