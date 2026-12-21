"""Compare selected clang-tidy diagnostics by check, source path and stripped source line."""

from collections import Counter
import json
from pathlib import Path
import re

BASELINE = Path(__file__).with_name("ci_warnings.json")
BLOCKING = {
    "bugprone-use-after-move", "bugprone-dangling-handle", "bugprone-exception-escape",
    "bugprone-suspicious-stringview-data-usage", "bugprone-invalid-enum-default-initialization",
    "bugprone-return-const-ref-from-parameter", "bugprone-stringview-nullptr",
}
DIAGNOSTIC = re.compile(r"^(.+?):(\d+):\d+: warning: .*? \[([^\]]+)\]$")


def findings(log, root):
    counts, locations, sources = Counter(), {}, {}
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if ": warning:" not in line or not (match := DIAGNOSTIC.match(line)):
                continue
            filename, number, checks = match.groups()
            for check in checks.split(","):
                check = check.strip()
                if check not in BLOCKING:
                    continue
                path = (root / filename).resolve()
                if not path.is_relative_to(root):
                    continue
                name = path.relative_to(root).as_posix()
                if not name.startswith(("src/", "tests/", "tools/")):
                    continue
                if path not in sources:
                    sources[path] = path.read_text(encoding="utf-8").splitlines()
                key = (check, name, sources[path][int(number) - 1].strip())
                counts[key] += 1
                locations.setdefault(key, []).append(number)
    return counts, locations


def regressions(log, root, baseline=BASELINE):
    counts, locations = findings(log, root)
    allowed = Counter(tuple(row) for row in json.loads(baseline.read_text(encoding="utf-8")))
    for key in counts - allowed:
        check, name, _ = key
        for number in locations[key][allowed[key]:]:
            yield f"{name}:{number} [{check}]"
