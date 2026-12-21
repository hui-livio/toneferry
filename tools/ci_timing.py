"""Record per-phase timings next to the CI reports, including failed commands."""

import json
import os
from pathlib import Path
import subprocess
import sys
import time


def record(directory, phase, seconds, status, **details):
    row = {
        "revision": os.getenv("GITHUB_SHA"), "run": os.getenv("GITHUB_RUN_ID"),
        "attempt": os.getenv("GITHUB_RUN_ATTEMPT"), "configuration": directory.name,
        "toolchain_cache": os.getenv("TONEFERRY_TOOLCHAIN_CACHE"),
        "phase": phase, "seconds": round(seconds, 2), "exit": status, **details,
    }
    try:
        with (directory / "ci-metrics.jsonl").open("a", encoding="utf-8") as output:
            print(json.dumps(row, sort_keys=True), file=output)
        if summary := os.getenv("GITHUB_STEP_SUMMARY"):
            with Path(summary).open("a", encoding="utf-8") as output:
                print(f"**{directory.name} / {phase}** · {seconds:.1f}s · exit {status}\n", file=output)
    except OSError:
        print("Could not write CI timings", file=sys.stderr)


if __name__ == "__main__":
    directory, phase, *command = sys.argv[1:]
    start = time.monotonic()
    code = subprocess.run(command).returncode
    record(Path(directory), phase, time.monotonic() - start, code)
    sys.exit(code)
