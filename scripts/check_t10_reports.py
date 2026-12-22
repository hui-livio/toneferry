"""Cross-check two manual T10 reports collected with the same binary and headphones."""

import argparse
import json
from pathlib import Path
import re


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def fingerprint(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value)


def node(value):
    require(isinstance(value, dict) and all(type(value[k]) is int and value[k] >= 0 for k in ("id", "instance")),
            "Invalid output node")
    require(value["hardware"] is None or fingerprint(value["hardware"]), "Invalid hardware digest")
    return value


def check_events(report, phases):
    require(report["mode"] == "manual", "Virtual runs cannot confirm physical routing")
    require(report["route_passed"] is True and report["listening_confirmed"] is True,
            "Route or listening confirmation missing")
    require(all(fingerprint(report[k]) for k in ("device_hash", "binary_sha256", "sample_sha256")),
            "Missing or invalid fingerprint")
    node(report["selected"])
    events = report["events"]
    require([event["phase"] for event in events] == phases, "Incomplete or reordered route events")
    for event in events:
        position = event["position_ms"]
        require(type(position) is int and position > 0, "Invalid playback position")
        if event["target"] is not None:
            node(event["target"])
        links = event["links"]
        require(isinstance(links, list) and all(type(link) is int for link in links), "Invalid links")
        if event["phase"] in ("detached", "present", "finished"):
            require(not links, "Unexpected playback while paused or finished")
        else:
            require(set(links) == {event["target"]["id"]}, "Missing or unexpected playback link")
    return events


def check_pair(first, second):
    require({first["policy"], second["policy"]} == {"follow", "fixed"}, "Need one follow and one fixed report")
    follow, fixed = (first, second) if first["policy"] == "follow" else (second, first)
    a, b, c = check_events(follow, ["initial", "switched", "returned"])
    playing, detached, present, resumed, finished = check_events(
        fixed, ["playing", "detached", "present", "resumed", "finished"])
    require(follow["binary_sha256"] == fixed["binary_sha256"], "Different test binaries")
    require(follow["device_hash"] == fixed["device_hash"], "Different headphone node names")
    initial = node(follow["initial"])
    require(a["target"] == c["target"] == initial and b["target"] == follow["selected"]
            and initial["id"] != b["target"]["id"], "Output did not switch and return")
    origin, = a["defaults"]
    require(fingerprint(origin) and origin != follow["device_hash"] and c["defaults"] == [origin]
            and b["defaults"] == [follow["device_hash"]], "Unexpected default device sequence")
    require(a["position_ms"] < b["position_ms"] < c["position_ms"], "Default playback did not advance")

    # PipeWire may recycle node IDs. Compare the instance within a run and hardware across runs.
    old = fixed["selected"]
    new = node(present["target"])
    require(playing["target"] == old and detached["target"] is None
            and new == resumed["target"] == finished["target"] and old["instance"] != new["instance"],
            "Missing removal or replacement of the fixed device")
    require(old["hardware"] == new["hardware"] == follow["selected"]["hardware"], "Hardware identity changed")
    require(playing["position_ms"] <= detached["position_ms"] == present["position_ms"]
            < resumed["position_ms"] <= finished["position_ms"], "Incorrect pause or resume position")
    require(type(fixed["link_additions"]) is int and fixed["link_additions"] >= 2,
            "Incomplete fixed route monitor")
    return old["hardware"] is not None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", nargs=2, type=Path)
    args = parser.parse_args()
    try:
        identified = check_pair(*(json.loads(path.read_text(encoding="utf-8")) for path in args.reports))
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"T10 evidence rejected: {error}") from error
    print("T10 manual reports consistent.")
    if not identified:
        print("No hardware fingerprint. Confirm headphone identity manually.")


if __name__ == "__main__":
    main()
