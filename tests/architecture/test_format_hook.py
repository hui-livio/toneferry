"""Exercise the actual pre-commit hook in disposable Git repositories."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
VERSION = (ROOT / "scripts/clang-format.version").read_text().strip()
LOCAL = Path(subprocess.check_output(
    ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"], cwd=ROOT, text=True
).strip()) / "toneferry-format/bin/clang-format"
FORMATTER = os.environ.get("CLANG_FORMAT", str(LOCAL) if LOCAL.exists() else "clang-format")
MESSAGE = "[test|git] 验证提交格式化\n\n检查实际提交内容。"


class FormatHook(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", CLANG_FORMAT=FORMATTER)
        self.git("init", "-q")
        self.git("config", "user.name", "Hook Test")
        self.git("config", "user.email", "hook@example.invalid")
        shutil.copytree(ROOT / ".githooks", self.root / ".githooks")
        for file in (".clang-format", "scripts/format.sh", "scripts/format_staged.py",
                     "scripts/clang-format.version", "scripts/enable_git_hooks.sh"):
            target = self.root / file
            target.parent.mkdir(exist_ok=True)
            shutil.copy2(ROOT / file, target)
        (self.root / "src").mkdir()
        self.git("add", ".clang-format", "scripts/clang-format.version")

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, env=self.env, capture_output=True,
                              check=True).stdout

    def enable(self):
        subprocess.run(["sh", "scripts/enable_git_hooks.sh"], cwd=self.root, env=self.env,
                       check=True, capture_output=True)

    def commit(self):
        self.git("commit", "-qm", MESSAGE)

    def test_initial_commit_and_partial_staging(self):
        self.enable()
        path = "src/two words\n中文.cppm"
        file = self.root / path
        file.write_bytes(b"int   value=1;\n")
        file.chmod(0o755)
        self.git("add", path)
        self.commit()
        self.assertEqual(self.git("show", "HEAD:" + path), b"int value = 1;\n")
        self.assertEqual(file.read_bytes(), b"int value = 1;\n")
        self.assertTrue(self.git("ls-files", "-s", path).startswith(b"100755"))
        file.write_bytes(b"int   value=2;\n")
        self.git("add", path)
        file.write_bytes(b"int   value=3;\n")
        self.commit()
        self.assertEqual(self.git("show", "HEAD:" + path), b"int value = 2;\n")
        self.assertEqual(file.read_bytes(), b"int   value=3;\n")

    def test_commit_all_and_staged_style(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int a;\n")
        self.git("add", "src")
        (self.root / ".clang-format").write_text("InvalidStyleKey: true\n")
        self.commit()
        self.git("restore", ".clang-format")
        file.write_bytes(b"int  a=2;\n")
        self.git("commit", "-am", MESSAGE)
        self.assertEqual(self.git("show", "HEAD:src/a.cpp"), b"int a = 2;\n")
        self.assertEqual(self.git("diff", "HEAD"), b"")

    def test_only_requires_formatted_input_and_preserves_other_staging(self):
        self.enable()
        self.commit()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\n")
        self.git("add", "src", "scripts/format.sh")
        before = self.git("write-tree")
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.git("commit", "--only", "-m", MESSAGE, "--", "src/a.cpp")
        self.assertIn(b"--only", error.exception.stderr)
        self.assertEqual(self.git("write-tree"), before)
        self.assertEqual(file.read_bytes(), b"int  a=1;\n")
        file.write_bytes(b"int a = 1;\n")
        self.git("commit", "--only", "-m", MESSAGE, "--", "src/a.cpp")
        self.assertEqual(self.git("status", "--short", "src"), b"")
        self.assertEqual(self.git("diff", "--cached", "--name-only"), b"scripts/format.sh\n")

    def test_crlf_and_partial_staging(self):
        self.enable()
        self.git("config", "core.autocrlf", "true")
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\r\n")
        self.git("add", "src")
        self.commit()
        self.assertEqual(file.read_bytes(), b"int a = 1;\r\n")
        self.assertEqual(self.git("show", "HEAD:src/a.cpp"), b"int a = 1;\n")
        self.assertEqual(self.git("status", "--short", "src"), b"")
        file.write_bytes(b"int  a=2;\r\n")
        self.git("add", "src")
        file.write_bytes(b"int  a=3;\r\n")
        self.commit()
        self.assertEqual(file.read_bytes(), b"int  a=3;\r\n")
        self.assertEqual(self.git("show", "HEAD:src/a.cpp"), b"int a = 2;\n")

    def test_format_only_change_and_merge(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int a;\n")
        self.git("add", "src")
        self.commit()
        base = self.git("rev-parse", "HEAD")
        file.write_bytes(b"int  a;\n")
        self.git("add", "src")
        with self.assertRaises(subprocess.CalledProcessError):
            self.commit()
        self.assertEqual(self.git("rev-parse", "HEAD"), base)
        self.assertEqual(self.git("status", "--short", "src"), b"")
        self.git("checkout", "-qb", "side")
        self.git("commit", "--allow-empty", "-m", MESSAGE)
        self.git("checkout", "-q", "-")
        self.git("merge", "--no-ff", "--no-commit", "side")
        file.write_bytes(b"int  a;\n")
        self.git("add", "src")
        self.commit()
        self.assertEqual(len(self.git("rev-list", "--parents", "-1", "HEAD").split()), 3)

    def test_staged_version(self):
        self.enable()
        version = self.root / "scripts/clang-format.version"
        version.write_text("0.0.0\n")
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a;\n")
        self.git("add", "src")
        self.commit()
        self.git("add", "scripts/clang-format.version")
        version.write_text(VERSION + "\n")
        file.write_bytes(b"int  b;\n")
        self.git("add", "src")
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.commit()
        self.assertIn(b"0.0.0", error.exception.stderr)

    def test_skip_unrelated_deleted_and_symlink(self):
        self.enable()
        (self.root / "src/old.cpp").write_bytes(b"int old;\n")
        self.git("add", "src")
        self.commit()
        self.env["CLANG_FORMAT"] = "/missing/clang-format"
        self.git("rm", "src/old.cpp")
        (self.root / "src").mkdir(exist_ok=True)
        (self.root / "other.cpp").write_bytes(b"int  other;\n")
        (self.root / "src/link.cpp").symlink_to("../other.cpp")
        self.git("add", "other.cpp", "src/link.cpp")
        self.commit()
        self.assertEqual(self.git("show", "HEAD:other.cpp"), b"int  other;\n")
        self.assertEqual(self.git("show", "HEAD:src/link.cpp"), b"../other.cpp")

    def test_concurrent_add_preserves_new_index(self):
        self.enable()
        self.commit()
        head = self.git("rev-parse", "HEAD")
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\n")
        self.git("add", "src")
        fake = self.root / "formatter"
        fake.write_text("""#!/bin/sh
set -e
if [ "$1" != "--version" ]; then
    echo 'int a = 2;' > src/a.cpp
    git add src/a.cpp
    echo 'int a = 3;' > src/a.cpp
fi
exec "$REAL_FORMATTER" "$@"
""")
        fake.chmod(0o755)
        self.env.update(CLANG_FORMAT=str(fake), REAL_FORMATTER=FORMATTER)
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.commit()
        self.assertIn(b"git diff --cached", error.exception.stderr)
        self.assertEqual(self.git("rev-parse", "HEAD"), head)
        self.assertEqual(self.git("show", ":src/a.cpp"), b"int a = 2;\n")
        self.assertEqual(file.read_bytes(), b"int a = 3;\n")
        self.assertFalse((self.root / ".git/index.lock").exists())

    def intercept_git(self, script):
        hook = self.root / ".githooks/pre-commit"
        hook.write_text(hook.read_text().replace("set -eu", 'set -eu\nexport PATH="$PWD:$PATH"'))
        wrapper = self.root / "git"
        wrapper.write_text("#!/bin/sh\nset -e\n" + script + '\nexec "$REAL_GIT" "$@"\n')
        wrapper.chmod(0o755)
        self.env["REAL_GIT"] = shutil.which("git")

    @unittest.skipUnless(os.name == "posix", "requires POSIX signals")
    def test_termination_during_update(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\n")
        self.git("add", "src")
        before = self.git("write-tree")
        self.intercept_git("""
if [ "$1" = update-index ]; then
    kill -TERM "$PPID"
    exit 1
fi
""")
        with self.assertRaises(subprocess.CalledProcessError):
            self.commit()
        self.assertFalse((self.root / ".git/index.lock").exists())
        self.assertEqual(self.git("write-tree"), before)
        self.assertEqual(file.read_bytes(), b"int  a=1;\n")
        self.git("add", "src")

    @unittest.skipUnless(os.name == "posix", "requires POSIX signals")
    def test_termination_while_holding_index_lock(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\n")
        self.git("add", "src")
        before = self.git("write-tree")
        interrupt = """
import os, runpy, signal
from pathlib import Path
replace = os.replace
def terminate_before_publish(src, dst):
    if Path(src).name == "index.lock":
        assert Path(src).exists()
        os.kill(os.getpid(), signal.SIGTERM)
    return replace(src, dst)
os.replace = terminate_before_publish
runpy.run_path("scripts/format_staged.py", run_name="__main__")
"""
        result = subprocess.run([sys.executable, "-c", interrupt, FORMATTER, ".cpp"],
                                cwd=self.root, env=self.env, capture_output=True)
        self.assertEqual(result.returncode, 143, result.stderr)
        self.assertFalse((self.root / ".git/index.lock").exists())
        self.assertEqual(self.git("write-tree"), before)
        self.commit()
        self.assertEqual(self.git("show", "HEAD:src/a.cpp"), b"int a = 1;\n")

    def test_concurrent_add_after_publish(self):
        self.enable()
        self.commit()
        head = self.git("rev-parse", "HEAD")
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int  a=1;\n")
        self.git("add", "src")
        self.intercept_git("""
if [ "$1" = rev-parse ] && [ "$3" = MERGE_HEAD ]; then
    echo 'int   late=2;' > src/a.cpp
    "$REAL_GIT" add src/a.cpp
fi
""")
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.commit()
        self.assertIn(b"git diff --cached", error.exception.stderr)
        self.assertEqual(self.git("rev-parse", "HEAD"), head)
        self.assertEqual(self.git("show", ":src/a.cpp"), b"int   late=2;\n")
        self.assertEqual(file.read_bytes(), b"int   late=2;\n")

    def test_existing_index_lock_and_manual_amend(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int a;\n")
        self.git("add", "src")
        self.commit()
        file.write_bytes(b"int  a;\n")
        self.git("add", "src")
        lock = self.root / ".git/index.lock"
        lock.write_bytes(b"other writer")
        command = ["./scripts/format.sh", "--staged"]
        result = subprocess.run(command, cwd=self.root, env=self.env, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(lock.read_bytes(), b"other writer")
        self.assertEqual(self.git("show", ":src/a.cpp"), b"int  a;\n")
        lock.unlink()
        subprocess.run(command, cwd=self.root, env=self.env, capture_output=True, check=True)
        self.git("commit", "--amend", "-m", MESSAGE + "修订。")
        self.assertEqual(self.git("status", "--short", "src"), b"")

    def test_amend_retry_after_format_only(self):
        self.enable()
        file = self.root / "src/a.cpp"
        file.write_bytes(b"int a;\n")
        self.git("add", "src")
        self.commit()
        tree = self.git("rev-parse", "HEAD^{tree}")
        file.write_bytes(b"int  a;\n")
        self.git("add", "src")
        args = ("commit", "--amend", "-m", MESSAGE + "修订。")
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.git(*args)
        self.assertIn(b"git commit --amend", error.exception.stderr)
        self.git(*args)
        self.assertEqual(self.git("rev-parse", "HEAD^{tree}"), tree)
        self.assertIn("修订。".encode(), self.git("log", "-1", "--format=%B"))

    def test_failure_is_atomic(self):
        self.enable()
        for name in ("a.cpp", "b.hpp.in"):
            (self.root / "src" / name).write_bytes(b"int   value=1;\n")
        self.git("add", "src")
        before = self.git("write-tree")
        fake = self.root / "formatter"
        self.env["CLANG_FORMAT"] = str(fake)
        for version in ("0.0.0", VERSION):
            fake.write_text(f'''#!/bin/sh
case "$*" in
    --version) echo 'clang-format version {version}' ;;
    *b.hpp.in*) exit {int(version == VERSION)} ;;
    *) echo 'int value = 1;' ;;
esac
''')
            fake.chmod(0o755)
            with self.assertRaises(subprocess.CalledProcessError):
                self.commit()
            self.assertEqual(self.git("write-tree"), before)
            self.assertEqual((self.root / "src/a.cpp").read_bytes(), b"int   value=1;\n")

    def test_existing_hook_is_preserved(self):
        existing = self.root / ".git/hooks/commit-msg"
        existing.write_text("#!/bin/sh\necho called > marker\n")
        existing.chmod(0o755)
        self.enable()
        self.enable()
        (self.root / "src/a.cpp").write_bytes(b"int  a;\n")
        self.git("add", "src")
        self.commit()
        self.assertEqual(self.git("show", "HEAD:src/a.cpp"), b"int a;\n")
        self.assertTrue((self.root / "marker").is_file())

    def test_existing_pre_commit_keeps_commit_message_check(self):
        existing = self.root / ".git/hooks/pre-commit"
        existing.write_text("#!/bin/sh\necho called > marker\n")
        existing.chmod(0o755)
        self.enable()
        with self.assertRaises(subprocess.CalledProcessError) as error:
            self.git("commit", "-m", "invalid")
        self.assertIn(b"-> invalid", error.exception.stderr)
        self.assertTrue((self.root / "marker").is_file())
        self.commit()

    def test_custom_path_is_preserved(self):
        self.git("config", "core.hooksPath", "custom")
        self.enable()
        self.assertEqual(self.git("config", "core.hooksPath"), b"custom\n")
        self.assertFalse((self.root / "custom").exists())


if __name__ == "__main__":
    unittest.main()
