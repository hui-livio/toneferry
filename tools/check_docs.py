"""Check inline local links and simple heading anchors in tracked Markdown files."""

from functools import cache
from pathlib import Path
import re
import subprocess
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[1]


def prose(path):
    fence = None
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        marker = re.match(r"^ {0,3}(`{3,}|~{3,})", line)
        if fence:
            if re.fullmatch(r" {0,3}" + fence + fence[0] + r"*\s*", line):
                fence = None
        elif marker:
            fence = marker[1]
        else:
            yield number, line


@cache
def anchors(path):
    result = set()
    for _, line in prose(path):
        if heading := re.match(r"^#{1,6}\s+(.+)", line):
            slug = re.sub(r"[^\w -]", "", heading[1].strip().lower()).replace(" ", "-")
            name = slug
            suffix = 0
            while name in result:
                suffix += 1
                name = f"{slug}-{suffix}"
            result.add(name)
    return result


def broken_links(root, source):
    for number, line in prose(source):
        for link in re.findall(r"\]\(([^\s)]+)\)", line):
            url = urlsplit(link)
            if url.scheme or url.netloc:
                continue
            path = unquote(url.path)
            target = (source.parent / path if path else source).resolve()
            if not target.is_relative_to(root) or not target.exists():
                yield number, link
            elif url.fragment and target.suffix == ".md" and unquote(url.fragment) not in anchors(target):
                yield number, link


if __name__ == "__main__":
    errors = 0
    files = subprocess.check_output(["git", "ls-files", "-z", "--", "*.md"], cwd=ROOT)
    for name in sorted(set(files.decode().split("\0")[:-1]) | {"README.md"}):
        source = ROOT / name
        if source.is_symlink() or not source.resolve().is_relative_to(ROOT) or not source.is_file():
            raise SystemExit(f"Expected a Markdown file: {source}")
        for number, link in broken_links(ROOT, source):
            print(f"{source.relative_to(ROOT)}:{number}: invalid local link: {link}")
            errors += 1
    if errors:
        raise SystemExit(f"{errors} invalid local links")
