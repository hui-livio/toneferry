"""Run full clang-tidy on the shared Debug build within the Linux runner budget."""

from collections import Counter
import json
import os
from pathlib import Path
import re
import subprocess
import sys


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


def summarize(log, status, files, jobs):
    # Publish only check IDs, not arbitrary source lines or diagnostic text.
    warnings = Counter()
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if ": warning:" in line and (match := re.search(r"\[([a-z0-9.-]+)\]$", line)):
                warnings[match[1]] += 1
    result = f"failed (exit {status})" if status else "passed"
    lines = [f"**clang-tidy** · {result} · {files} files selected · {jobs} workers"]
    if warnings:
        lines.append(f"{warnings.total()} warning diagnostics with check IDs. Most frequent checks:")
        lines.extend(f"- `{name}` ({count})" for name, count in warnings.most_common(5))
    print("\n".join(lines))
    if summary := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as output:
            print("\n".join(lines), file=output, end="\n\n")


def main():
    build = Path("build/debug")
    log = build / "clang-tidy.log"
    cpus = int(subprocess.check_output(["nproc"], text=True))
    jobs = worker_count(cpus, available_memory())
    with log.open("w", encoding="utf-8") as output:
        database = json.loads((build / "compile_commands.json").read_text())
        pattern, files = source_filter(Path.cwd(), database)
        print(f"Running clang-tidy on {files} files with {jobs} workers", flush=True)
        status = subprocess.run([
            "run-clang-tidy", "-p", build, "-j", str(jobs), "-quiet", pattern,
        ], stdout=output, stderr=subprocess.STDOUT).returncode
    try:
        summarize(log, status, files, jobs)
    except OSError:
        print("Could not write the clang-tidy summary", file=sys.stderr)
    return status


if __name__ == "__main__":
    sys.exit(main())
