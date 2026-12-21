"""Format index blobs, including when Git provides a temporary GIT_INDEX_FILE."""

from contextlib import suppress
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile


def git(*args, data=None, index=None):
    env = None if index is None else {**os.environ, "GIT_INDEX_FILE": str(index)}
    return subprocess.check_output(["git", *args], input=data, env=env)


def git_path(name):
    return Path(os.fsdecode(git("rev-parse", "--git-path", name)[:-1]))


def staged_files(suffixes):
    raw = git("diff", "--cached", "--raw", "--no-abbrev", "--no-renames", "--diff-filter=AMT",
              "-z", "--", "src/", "tests/", "tools/")
    fields = iter(raw.split(b"\0")[:-1])
    for header, name in zip(fields, fields):
        _, mode, _, oid, _ = header.split()
        if mode in (b"100644", b"100755") and name.endswith(suffixes):
            yield mode, oid, name


def sync_worktree(path, oid, new_oid, source, formatted):
    if not path.is_file() or path.resolve() != path.absolute() or path.stat().st_nlink != 1:
        return False
    current = path.read_bytes()
    if current != source:
        # Compare checkout representations so CRLF conversion cannot hide a partial edit.
        if current != git("cat-file", "--filters", f"--path={path}", oid):
            return False
        formatted = git("cat-file", "--filters", f"--path={path}", new_oid)
    if path.read_bytes() != current:
        return False
    path.write_bytes(formatted)
    return True


def verify_index(index, expected):
    if index.read_bytes() != expected:
        sys.exit("ToneFerry: 格式化期间暂存区已变化，已保留最新内容。请检查 git diff --cached 后重试。")


def publish_index(index, snapshot, candidate, records):
    # Prepare off-lock so an interrupted Git child cannot strand the repository lock.
    candidate.write_bytes(snapshot)
    git("update-index", "-z", "--index-info", data=records, index=candidate)
    expected = candidate.read_bytes()
    lock = index.with_name(index.name + ".lock")
    try:
        os.link(candidate, lock)
        verify_index(index, snapshot)
        os.replace(lock, index)
    except FileExistsError:
        sys.exit("ToneFerry: Git 索引正在使用，请稍后检查 git diff --cached 并重试。")
    finally:
        # A competing writer may already own a new lock after the rename.
        with suppress(FileNotFoundError):
            if lock.samefile(candidate):
                lock.unlink()
    return expected


def stop_on_signal(signum, frame):
    # Unwind the publication and temporary-directory cleanup on catchable termination.
    sys.exit(128 + signum)


def check_formatter(formatter):
    version = git("show", ":scripts/clang-format.version").decode().strip()
    try:
        actual = subprocess.check_output([formatter, "--version"], text=True)
    except (OSError, subprocess.CalledProcessError):
        actual = ""
    if not re.search(r"\bversion " + re.escape(version) + r"(?:\s|$)", actual):
        sys.exit(f"ToneFerry: 需要 clang-format {version}，当前为 {actual.strip() or '不可用'}。"
                 "请按 AGENTS.md 安装或设置 CLANG_FORMAT。")


def format_files(formatter, files, directory):
    records = bytearray()
    changes = []
    style = directory / ".clang-format"
    style.write_bytes(git("show", ":.clang-format"))
    for mode, oid, name in files:
        path = Path(os.fsdecode(name))
        source = git("cat-file", "blob", oid)
        formatted = subprocess.check_output(
            [formatter, f"--style=file:{style}", f"--assume-filename={path}", "--Werror"],
            input=source,
        )
        if formatted == source:
            continue
        # A path-limited commit publishes a separate index after the hook returns.
        if Path(os.environ.get("GIT_INDEX_FILE", "")).name.startswith("next-index-"):
            sys.exit(f"ToneFerry: {path} 需要格式化。指定路径提交（--only）时无法同步暂存区，"
                     "请先单独格式化目标文件再重试。")
        new_oid = git("hash-object", "-w", "--stdin", data=formatted).strip()
        records.extend(mode + b" " + new_oid + b"\t" + name + b"\0")
        changes.append((path, oid, new_oid, source, formatted))
    return records, changes


def main(formatter, *suffixes):
    index = git_path("index").resolve()
    if not index.exists():
        return
    snapshot = index.read_bytes()
    files = list(staged_files(tuple(map(os.fsencode, suffixes))))
    if not files:
        return
    check_formatter(formatter)
    with tempfile.TemporaryDirectory(dir=index.parent) as temp:
        directory = Path(temp)
        records, changes = format_files(formatter, files, directory)
        if not records:
            return verify_index(index, snapshot)
        expected = publish_index(index, snapshot, directory / "index", records)

    for path, oid, new_oid, source, formatted in changes:
        if not sync_worktree(path, oid, new_oid, source, formatted):
            print(f"ToneFerry: {path} 仅更新暂存区，保留工作区内容。", file=sys.stderr)
    print(f"ToneFerry: 已格式化 {len(changes)} 个暂存文件。")

    # Only guard against a newly empty diff. Preserve merges and explicit empty commits.
    empty = (os.environ.get("TONEFERRY_PRE_COMMIT") and not git_path("MERGE_HEAD").exists()
             and not git("diff", "--cached", "--name-only", "-z", "--ignore-submodules=none"))
    # Git rereads the index after pre-commit. Refuse edits made during worktree sync.
    verify_index(index, expected)
    if empty:
        sys.exit("ToneFerry: 格式化后没有待提交的变更，已停止提交。"
                 "如需修订提交信息，请直接重试原 git commit --amend 命令。")


if __name__ == "__main__":
    for name in ("SIGTERM", "SIGHUP", "SIGINT"):
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), stop_on_signal)
    try:
        main(*sys.argv[1:])
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"ToneFerry: 格式化失败，提交已停止。{error}")
