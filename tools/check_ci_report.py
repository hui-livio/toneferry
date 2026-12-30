"""Require selected CTest cases to run exactly once, even if CTest returned success."""

import argparse
from collections import Counter
from html import escape
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

from ci_timing import record

ACCEPTANCE = {"FIRST-01", "LOCAL-01"}
CORE = {
    *ACCEPTANCE, "core.host", "architecture.module_layout", "architecture.playback_comments",
    "architecture.release_assets", "DB-06.storage_schema", "DB-15.schema",
}
FULL_DESKTOP = {
    *CORE, "architecture.dependency_reconfigure", "desktop.local_playback",
    "desktop.mpris", "desktop.installed_runtime",
}
INSTALLED = {
    "desktop.installed_runtime", "local_media.installed_revocation",
    "local_media.installed_provider_isolation", "local_media.installed_file_replacement",
}
ARCH_PACKAGE_CASES = {
    *ACCEPTANCE, *INSTALLED, "desktop.installed_provider_invalid_signature",
    "desktop.installed_open", "desktop.installed_open_playback", "desktop.installed_media_control",
    "desktop.installed_provider_missing", "desktop.installed_local_source_toggle",
    "desktop.installed_sample_playback", "desktop.installed_local_file_playback",
    "local_media.installed_playback", "local_media.installed_missing_file",
}
REQUIRED = {
    "base": CORE,
    "installed": INSTALLED,
    "full-desktop": FULL_DESKTOP,
    "custom-uuid": {"uuid.custom", "uuid.host_failure"},
    "sample-preview": {
        "sample.decode_bundled_flac", "sample.reject_other_input",
        "sample.embedded_resource", "sample.lifecycle",
    },
    "desktop": {
        "desktop.success", "desktop.missing_track", "desktop.close_pending",
        "desktop.shutdown_from_completion", "desktop.close_from_completion",
    },
    "offline": {
        "desktop.installed_provider_slots", "pipewire.session_route", "pipewire.route_evidence",
        "local_media.distribution", "local_media.authorized_sources", "desktop.installed_provider_invalid_signature",
        *FULL_DESKTOP, "offline-acceptance", "desktop.installed_media_control",
        "desktop.installed_open_playback", "desktop.installed_provider_missing",
        "desktop.installed_local_source_toggle", "desktop.installed_sample_playback",
        "desktop.installed_local_file_playback", "local_media.installed_playback",
        "local_media.installed_missing_file",
    },
    # The slot fixture in the offline CI profile is registered only for the test key.
    "arch-release": {
        *FULL_DESKTOP, *ARCH_PACKAGE_CASES, "offline-acceptance", "local_media.distribution",
        "local_media.authorized_sources", "desktop.build_tree_provider", "desktop.instance_bus",
        "desktop.local_playback.queue_restart", "desktop.local_playback.queue_navigation",
        "desktop.local_playback.signed_provider", "desktop.local_playback.settings",
        "pipewire.fixed_route", "pipewire.session_route", "pipewire.route_evidence", "pipewire.follow_evidence",
    },
}


def verify(suite, profile, *, package_sha=None):
    cases = list(suite.iter("testcase"))
    required = {"toneferry." + name for name in REQUIRED[profile]}
    counts = Counter(case.get("name") or "(unnamed)" for case in cases)
    problems = [f"missing: {name}" for name in sorted(required - counts.keys())]
    for name, count in sorted(counts.items()):
        if count > 1:
            problems.append(f"duplicate ({count}): {name}")
    if profile == "installed":
        problems.extend(f"unexpected: {name}" for name in sorted(counts.keys() - required))

    # Standard builds register both offline IDs even when acceptance is disabled.
    disabled = set()
    if profile in {"base", "full-desktop"}:
        disabled = {"toneferry." + name for name in ACCEPTANCE}
    for case in cases:
        name = case.get("name")
        if not name:
            problems.append("testcase missing its name")
            continue
        status = case.get("status", "unknown")
        issue = next((tag for tag in ("failure", "error", "skipped") if case.find(tag) is not None), None)
        if issue or (status != "run" and not (name in disabled and status == "disabled")):
            problems.append(f"{issue or status}: {name}")
    if problems:
        raise ValueError("\n".join(problems))
    if profile == "arch-release":
        verify_arch_package(cases, package_sha)


def verify_arch_package(cases, package_sha):
    """Require the selected archive in every installation fixture, before any negative mutation."""
    prefix = "ToneFerry Arch package SHA-256: "
    for case in cases:
        name = case.get("name")
        if name.removeprefix("toneferry.") in ARCH_PACKAGE_CASES:
            markers = [line.removeprefix(prefix) for node in case.findall("system-out")
                       for line in (node.text or "").splitlines() if line.startswith(prefix)]
            if package_sha is None and markers:
                package_sha = markers[0]
            if markers != [package_sha] or not re.fullmatch("[0-9a-f]{64}", package_sha):
                raise ValueError(f"Missing or mismatched Arch package evidence: {name}")


def summarize(profile, report, status):
    # Keep arbitrary test output in the artifact, not in workflow commands or Markdown.
    details = []
    try:
        suite = ET.parse(report)
        verify(suite, profile)
    except (OSError, ET.ParseError):
        details.append("JUnit report missing, unreadable or invalid")
    except ValueError as error:
        details.extend(str(error).splitlines())
    if status:
        details.insert(0, f"CTest exited with code {status}")

    if details:
        lines = [f"**{profile}** · failed"]
        rows = details[:15]
        if len(details) > len(rows):
            rows.append(f"... {len(details) - len(rows)} more issues")
    else:
        counts = Counter(case.get("status") for case in suite.iter("testcase"))
        lines = [f"**{profile}** · {counts['run']} passed · {counts['disabled']} disabled"]
        times = []
        for case in suite.iter("testcase"):
            try:
                seconds = float(case.get("time", "0"))
            except ValueError:
                continue
            if seconds >= 1 and case.get("status") == "run":
                times.append((seconds, case.get("name", "")))
        rows = [f"{seconds:.2f}s  {name}" for seconds, name in sorted(times, reverse=True)[:3]]

    print(lines[0])
    if rows:
        safe = [escape(" ".join(row.split())[:240]) for row in rows]
        lines.append("<pre>" + "\n".join(safe) + "</pre>")
        for row in safe:
            print(f"  - {row}")
    if summary := os.getenv("GITHUB_STEP_SUMMARY"):
        try:
            with Path(summary).open("a", encoding="utf-8") as output:
                print("\n".join(lines), file=output, end="\n\n")
        except OSError:
            print("Could not append the GitHub step summary", file=sys.stderr)
    return status or int(bool(details))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=REQUIRED)
    parser.add_argument("report", type=Path)
    parser.add_argument("--run", nargs=argparse.REMAINDER, help="Run CTest with these arguments first")
    args = parser.parse_args()
    status = 0
    if args.run is not None:
        if args.report.suffix != ".xml":
            parser.error("CTest output must be an XML file")
        # A failed launch must never publish results from an earlier run.
        args.report.unlink(missing_ok=True)
        start = time.monotonic()
        status = subprocess.run([
            "ctest", *args.run, "--no-tests=error", "--output-on-failure",
            "--output-junit", args.report.absolute(),
        ]).returncode
    result = summarize(args.profile, args.report, status)
    if args.run is not None:
        record(args.report.parent, "ctest-" + args.profile, time.monotonic() - start, result)
    return result


if __name__ == "__main__":
    sys.exit(main())
