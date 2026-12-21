"""Run clang-tidy on the shared Debug build within the Linux runner budget."""

from collections import Counter
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time

from ci_timing import record
from ci_warnings import regressions


def worker_count(cpus, available_mib):
    # Reserve 2 GiB for the runner and operating system.
    # Module-heavy checks need more headroom than the average translation unit.
    return max(1, min(4, cpus, (available_mib - 2048) // 1536))


def available_memory(meminfo=Path("/proc/meminfo"), group=Path("/sys/fs/cgroup")):
    for line in meminfo.read_text().splitlines():
        if line.startswith("MemAvailable:"):
            available = int(line.split()[1]) // 1024
            break
    else:
        return 0
    # /proc/meminfo may describe the host rather than the job container.
    if (group / "memory.max").is_file():
        limit = (group / "memory.max").read_text().strip()
        if limit != "max":
            used = int((group / "memory.current").read_text())
            available = min(available, (int(limit) - used) // (1024 * 1024))
    return available


def source_filter(root, database):
    # Use the same absolute paths as run-clang-tidy. Never deduplicate compile
    # commands: one module may be consumed under several sets of flags.
    pattern = re.compile("^" + re.escape(str(root)) + r"/(src|tests|tools)/")
    paths = {os.path.abspath(os.path.join(row["directory"], row["file"])) for row in database}
    selected = {path for path in paths if pattern.match(path)}
    if not selected:
        raise ValueError("The compilation database contains no project sources")
    return pattern.pattern, len(selected)


def leaf_filter(root, database, requested, build):
    """Narrow only when each changed file is compiled and exports no module or include."""
    if not isinstance(requested, list) or not requested:
        return None
    paths = {root / name for name in requested}
    if any(path.suffix != ".cpp" or path.resolve() != path or
           not any(path.is_relative_to(root / folder) for folder in ("src", "tests", "tools"))
           for path in paths):
        return None
    outputs = {path: set() for path in paths}
    for row in database:
        directory = Path(row["directory"])
        source = directory / row["file"]
        if source not in outputs:
            continue
        obj = directory / row["output"]
        scan = json.loads(Path(str(obj) + ".ddi").read_text())
        rule, = scan["rules"]
        if scan["version"] != 1 or rule.get("provides") or directory / rule["primary-output"] != obj:
            return None
        outputs[source].add(str(obj.relative_to(build)))
    if not all(outputs.values()):
        return None

    # A .cpp can also be included textually. All Ninja consumers must be the
    # very same outputs checked above, otherwise check the complete database.
    deps = subprocess.check_output(["ninja", "-C", build, "-t", "deps"], text=True)
    observed = {path: set() for path in paths}
    for record in deps.strip().split("\n\n"):
        header, *inputs = record.splitlines()
        if not header.endswith("(VALID)"):
            return None
        target, _ = header.split(": #deps ", 1)
        for item in inputs:
            path = item.strip()
            if path.endswith(".cpp") and (source := (build / path).resolve()) in observed:
                observed[source].add(target)
    if observed != outputs:
        return None
    return "^(?:" + "|".join(re.escape(str(path)) for path in sorted(paths)) + ")$", len(paths)


def selection(root, database, build, candidates):
    if candidates:
        try:
            selected = leaf_filter(root, database, json.loads(candidates), build)
            if selected:
                return selected
        except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError):
            pass
        print("Incremental dependencies not confirmed, using the full compilation database.")
    return source_filter(root, database)


def check_coverage(log, database, pattern):
    """Compare completed run-clang-tidy invocations with the requested source set."""
    expected = {os.path.abspath(os.path.join(row["directory"], row["file"])) for row in database}
    expected = {name for name in expected if re.search(pattern, name)}
    completed = Counter()
    # run-clang-tidy prints the shell-quoted command after each process exits.
    progress = re.compile(r"^\[\s*\d+/\d+\]\[[0-9.]+s\] (.+)$")
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            match = progress.match(line)
            if not match:
                continue
            try:
                command = shlex.split(match[1])
            except ValueError:
                continue
            if command and Path(command[0]).name == "clang-tidy":
                completed[command[-1]] += 1
    issues = [f"missing: {name}" for name in sorted(expected - completed.keys())]
    issues.extend(f"unexpected: {name}" for name in sorted(completed.keys() - expected))
    issues.extend(f"duplicate: {name}" for name, count in completed.items() if count > 1)
    return len(completed), issues


def summarize(log, status, files, jobs, new=(), coverage=(), completed=None):
    # Publish only check IDs, not arbitrary source lines or diagnostic text.
    warnings = Counter()
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if ": warning:" in line and (match := re.search(r"\[([a-z0-9.-]+)\]$", line)):
                warnings[match[1]] += 1
    result = f"failed (exit {status})" if status else "passed"
    progress = f"{completed}/{files} files reported" if completed is not None else f"{files} files selected"
    lines = [f"**clang-tidy** · {result} · {progress} · {jobs} workers"]
    if coverage:
        lines.append(f"{len(coverage)} file coverage issues. See the job log for affected paths.")
    if new:
        lines.append(f"{len(new)} new blocking diagnostics. See the clang-tidy log for details.")
    if warnings:
        lines.append(f"{warnings.total()} warning diagnostics with check IDs. Most frequent checks:")
        lines.extend(f"- `{name}` ({count})" for name, count in warnings.most_common(5))
    print("\n".join(lines))
    if summary := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as output:
            print("\n".join(lines), file=output, end="\n\n")
    return warnings


def main():
    build = Path("build/debug")
    log = build / "clang-tidy.log"
    cpus = int(subprocess.check_output(["nproc"], text=True))
    jobs = worker_count(cpus, available_memory())
    start = time.monotonic()
    with log.open("w", encoding="utf-8") as output:
        database = json.loads((build / "compile_commands.json").read_text())
        candidates = os.getenv("CI_TIDY_FILES") if os.getenv("GITHUB_EVENT_NAME") == "pull_request" else None
        pattern, files = selection(Path.cwd(), database, build.absolute(), candidates)
        print(f"Running clang-tidy on {files} files with {jobs} workers", flush=True)
        status = subprocess.run([
            "run-clang-tidy", "-p", build, "-j", str(jobs), "-quiet", pattern,
        ], stdout=output, stderr=subprocess.STDOUT).returncode
    completed, coverage = check_coverage(log, database, pattern)
    for issue in coverage[:20]:
        print(f"clang-tidy coverage: {issue}")
    if completed != files and not coverage:
        coverage.append(f"expected {files} files but matched {completed}")
    new = list(regressions(log, Path.cwd()))
    for diagnostic in new[:20]:
        print(f"New blocking warning: {diagnostic}")
    status = status or int(bool(new or coverage))
    try:
        warnings = summarize(log, status, files, jobs, new, coverage, completed)
        record(build, "clang-tidy", time.monotonic() - start, status, files=files, jobs=jobs,
               warnings=warnings, new_blocking=len(new), completed=completed, coverage_issues=len(coverage))
    except OSError:
        print("Could not write the clang-tidy summary", file=sys.stderr)
    return status


if __name__ == "__main__":
    sys.exit(main())
