"""Use documentation checks only when the entire tested change is known."""

import json
import os
from pathlib import Path
import re
import subprocess


DOCUMENTATION = re.compile(
    rb"README\.md|AGENTS\.md|(?:docs|notes)/[^\r\n]+\.md|design/[^/\r\n]+\.md"
    rb"|\.agents/skills/[^/\r\n]+/SKILL\.md"
)


def changes(base, head, *, push=False):
    """Return None for the full path, [] for docs, or modified implementation paths."""
    if not base or not head:
        return None
    commit, *parents = subprocess.check_output(
        ["git", "show", "-s", "--format=%H %P", "HEAD"], text=True
    ).split()
    if push:
        # A depth-two checkout can prove the entire update for a single commit
        # or a merge into the old tip. Never inspect just the last of many commits.
        if head != commit or not parents or parents[0] != base:
            return None
    elif parents != [base, head]:
        return None

    # No rename detection: moving source into docs must expose its deletion.
    diff = subprocess.check_output([
        "git", "diff", "--no-renames", "--ignore-submodules=none", "--raw", "-z", base, "HEAD", "--",
    ])
    records = diff.split(b"\0")[:-1]
    if not records or len(records) % 2:
        return None
    files = []
    for metadata, path in zip(records[::2], records[1::2]):
        old, new, _, _, status = metadata[1:].split()
        if {old, new} - {b"000000", b"100644"}:
            return None
        if DOCUMENTATION.fullmatch(path):
            continue
        if push or status != b"M" or not re.fullmatch(rb"(src|tests|tools)/[a-zA-Z0-9_./-]+[.]cpp", path):
            return None
        files.append(path.decode("ascii"))
    return files if len(json.dumps(files)) <= 8192 else None


def select_changes(event):
    if event.get("GITHUB_EVENT_NAME") == "push" and event.get("PUSH_FORCED") == "false":
        return changes(event.get("PUSH_BEFORE"), event.get("PUSH_AFTER"), push=True)
    if event.get("GITHUB_EVENT_NAME") == "pull_request":
        return changes(event.get("PR_BASE"), event.get("PR_HEAD"))
    return None


def plan(event):
    files = select_changes(event)
    presets = ["debug", "release", "gcc-debug", "asan"]
    if not files:
        presets.append("gcc-rel")
    matrix = [{"preset": p, "profile": "full-desktop" if p in {"debug", "release"} else "base"}
              for p in presets]
    return {"docs_only": files == [], "matrix": {"include": matrix}, "tidy_files": files or []}


if __name__ == "__main__":
    selected = plan(os.environ)
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        for key, value in selected.items():
            print(f"{key}={json.dumps(value)}", file=output)
    if selected["docs_only"]:
        print("Documentation checks only")
    else:
        print("Build presets:", [row["preset"] for row in selected["matrix"]["include"]])
