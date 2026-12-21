"""Use documentation checks only when the entire tested change is known."""

import os
from pathlib import Path
import re
import subprocess


DOCUMENTATION = re.compile(
    rb"README\.md|AGENTS\.md|(?:docs|notes)/[^\r\n]+\.md|design/[^/\r\n]+\.md"
    rb"|\.agents/skills/[^/\r\n]+/SKILL\.md"
)


def docs_only(base: str, head: str, *, push=False) -> bool:
    if not base or not head:
        return False
    commit, *parents = subprocess.check_output(
        ["git", "show", "-s", "--format=%H %P", "HEAD"], text=True
    ).split()
    if push:
        # A depth-two checkout can prove the entire update for a single commit
        # or a merge into the old tip. Never inspect just the last of many commits.
        if head != commit or not parents or parents[0] != base:
            return False
    elif parents != [base, head]:
        return False

    # No rename detection: moving source into docs must expose its deletion.
    diff = subprocess.check_output([
        "git", "diff", "--no-renames", "--ignore-submodules=none", "--raw", "-z", base, "HEAD", "--",
    ])
    records = diff.split(b"\0")[:-1]
    if not records or len(records) % 2:
        return False
    for metadata, path in zip(records[::2], records[1::2]):
        old, new, *_ = metadata[1:].split()
        # A symlink or a submodule can change build inputs even with a .md suffix.
        if {old, new} - {b"000000", b"100644"} or not DOCUMENTATION.fullmatch(path):
            return False
    return True


def select_docs_only(event):
    if event.get("GITHUB_EVENT_NAME") == "push":
        return event.get("PUSH_FORCED") == "false" and docs_only(
            event.get("PUSH_BEFORE", ""), event.get("PUSH_AFTER", ""), push=True
        )
    return event.get("GITHUB_EVENT_NAME") == "pull_request" and docs_only(
        event.get("PR_BASE", ""), event.get("PR_HEAD", "")
    )


if __name__ == "__main__":
    short = select_docs_only(os.environ)
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        print(f"docs_only={str(short).lower()}", file=output)
    print("Documentation checks only" if short else "Full build and analysis")
