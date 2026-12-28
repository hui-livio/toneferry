"""Collect T10 evidence from fixed and default PipeWire routes without changing server policy."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def read_graph():
    return json.loads(subprocess.check_output(["pw-dump", "-N"], timeout=5))


def inventory(graph=None):
    if graph is None:
        graph = read_graph()
    props = {obj["id"]: obj.get("info", {}).get("props", {}) for obj in graph}
    nodes = {obj["id"]: props[obj["id"]] for obj in graph if obj["type"].endswith(":Node")}
    defaults = [entry["value"]["name"] for obj in graph
                if obj.get("props", {}).get("metadata.name") == "default"
                for entry in obj.get("metadata", []) if entry.get("key") == "default.audio.sink"
                and entry.get("subject") == 0 and isinstance(entry.get("value"), dict)]
    sinks = {}
    for index, node in nodes.items():
        if node.get("media.class") != "Audio/Sink":
            continue
        name = node["node.name"]
        require(name not in sinks, "Ambiguous output node name")
        owner = props.get(node.get("device.id"), {})
        serial = owner.get("device.serial") or owner.get("device.bus-path")
        sinks[name] = {
            "id": index, "instance": node["object.serial"],
            "hardware": digest(str(serial)) if serial else None,
        }
    sources = [i for i, node in nodes.items() if node.get("node.name") == "ToneFerry"]
    targets = [obj["info"]["input-node-id"] for obj in graph if obj["type"].endswith(":Link")
               and obj["info"]["output-node-id"] in sources]
    return sinks, targets, defaults


def check_desktop_stream(graph, pid, device, fixed):
    """Bind a private stereo playback graph to the process and the selected sink instance."""
    sinks, targets, _ = inventory(graph)
    require(device in sinks, "Missing selected sink")
    sink = sinks[device]
    props = {obj["id"]: obj.get("info", {}).get("props", {}) for obj in graph}
    players = [obj for obj in graph if obj["type"].endswith(":Node")
               and props[obj["id"]].get("node.name") == "ToneFerry"]
    require(len(players) == 1 and players[0]["info"].get("state") == "running", "Expected one running stream")
    source = players[0]["id"]
    stream = props[source]
    clients = {obj["id"] for obj in graph if obj["type"].endswith(":Client")}
    client = stream.get("client.id")
    require(client in clients and props[client].get("pipewire.sec.pid") == pid, "Unexpected playback process")
    edges = [obj["info"] for obj in graph if obj["type"].endswith(":Link")
             and obj["info"]["output-node-id"] == source]
    require(targets == [sink["id"]] * 2 and all(edge.get("state") == "active" for edge in edges)
            and len({edge["input-port-id"] for edge in edges}) == 2
            and len({edge["output-port-id"] for edge in edges}) == 2, "Expected two active stereo links")
    if fixed:
        require(stream.get("target.object") == sink["instance"], "Stream targets a different sink instance")
        require(all(stream.get("node.dont-" + flag) is True for flag in ("move", "fallback", "reconnect")),
                "Fixed stream allows automatic rerouting")
    return stream["object.serial"]


def check_links(stream, device):
    # Inspect additions throughout the run, including short-lived links between snapshots.
    stream.seek(0)
    source = False
    count = 0
    for line in stream:
        if line.startswith("*") or (line.startswith("-") and not line.startswith("-  |")):
            source = line.startswith("*ToneFerry:output_")
        if source and line.startswith("+  |-> "):
            require(line.strip().rsplit(":", 1)[0] == "+  |-> " + device, "Unexpected output link")
            count += 1
    require(count >= 2, "Incomplete PipeWire link monitor evidence")
    return count


def exercise(args, report, sample, monitor):
    device = args.device
    expected = report["selected"]
    sinks, links, defaults = inventory()
    require(sinks.get(device) == expected and not links and device not in defaults,
            "Route changed before initial playback")
    env = dict(os.environ, TONEFERRY_ROUTE_DEVICE=device, TONEFERRY_ROUTE_SAMPLE=str(sample))
    player = subprocess.Popen([args.binary, "[pw-evidence]"], env=env, text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        for line in player.stdout:
            if not line.startswith("T10 "):
                print(line, end="")
                continue
            _, phase, position = line.split()
            sinks, targets, defaults = inventory()
            current = sinks.get(device)
            report["events"].append(dict(phase=phase, position_ms=int(position), target=current, links=targets,
                                         defaults=[digest(name) for name in defaults]))
            require(monitor.poll() is None, "PipeWire link monitor exited")
            if phase in ("playing", "resumed"):
                require(current and targets and set(targets) == {current["id"]}, "Unexpected playback route")
                require(current == expected, "Selected sink changed during playback")
            if phase == "playing":
                if args.fixture:
                    Path("playing").touch()
                else:
                    print("Unplug the selected headphones now. Listen for speaker output.", flush=True)
            elif phase == "detached":
                require(not current and not targets, "Fixed route was not released")
                require(any(name in sinks for name in defaults), "Missing live fallback during interruption")
                if args.fixture:
                    Path("detached").touch()
                else:
                    print("Reconnect the same device. Check that playback remains paused.", flush=True)
            elif phase == "finished":
                require(current == expected and not targets, "Route failed to close at track end")
            elif phase == "present":
                require(current and not targets, "Playback restarted without permission")
                require(current["instance"] != expected["instance"], "Missing node replacement")
                require(current["hardware"] == expected["hardware"], "Hardware identity changed")
                expected = current
                if not args.fixture:
                    print(f"Reconnected {device!r}, instance {current['instance']}")
                    require(input("Confirm same headphones and no speaker output. Type resume: ") == "resume",
                            "Operator did not confirm the route")
                else:
                    time.sleep(0.3)
                recheck, links, _ = inventory()
                require(recheck.get(device) == expected and not links, "Route changed before explicit resume")
                player.stdin.write("resume\n")
                player.stdin.flush()
        require(player.wait(timeout=5) == 0, "Session probe failed")
        require([e["phase"] for e in report["events"]] ==
                ["playing", "detached", "present", "resumed", "finished"], "Incomplete session evidence")
    finally:
        if player.poll() is None:
            player.kill()
        player.wait()


def follow_default(args, report, sample, initial):
    alternate = args.follow
    env = dict(os.environ, TONEFERRY_ROUTE_SAMPLE=str(sample), TONEFERRY_ROUTE_INITIAL=initial,
               TONEFERRY_ROUTE_ALTERNATE=alternate)
    expected = [("initial", initial), ("switched", alternate), ("returned", initial)]
    events = report["events"]
    with subprocess.Popen([args.binary, "[pw-follow-evidence]"], env=env, text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as player:
        try:
            for line in player.stdout:
                if not line.startswith("T10 "):
                    print(line, end="")
                    continue
                _, phase, position = line.split()
                require(len(events) < len(expected), "Unexpected extra route event")
                stage, name = expected[len(events)]
                sinks, targets, defaults = inventory()
                previous = events[-1]["position_ms"] if events else 0
                events.append(dict(phase=phase, position_ms=int(position), target=sinks.get(name),
                                   links=targets, defaults=[digest(item) for item in defaults]))
                require(phase == stage and int(position) > previous, "Unexpected phase or stalled position")
                require(sinks.get(initial) == report["initial"] and sinks.get(alternate) == report["selected"],
                        "Output disappeared or changed identity")
                require(defaults == [name] and set(targets) == {sinks[name]["id"]},
                        "Playback links do not match the new default")
                if len(events) < len(expected):
                    if args.fixture:
                        Path("follow-" + phase).touch()
                    else:
                        print(f"Switch system default to {expected[len(events)][1]!r} within 25 seconds. "
                              "Keep both devices connected.", flush=True)
                else:
                    player.stdin.write("captured\n")
                    player.stdin.flush()
            require(player.wait(timeout=5) == 0 and len(events) == 3, "Incomplete default route evidence")
        finally:
            if player.poll() is None:
                player.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path, help="toneferry_pipewire_session_tests")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--list", action="store_true", help="list outputs without opening a stream")
    mode.add_argument("--device", help="exact PipeWire node.name of the fixed output")
    mode.add_argument("--follow", help="alternate node.name for a system default round trip")
    parser.add_argument("--fixture", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    args.binary = args.binary.resolve()
    try:
        sinks, targets, defaults = inventory()
    except (OSError, subprocess.SubprocessError, json.JSONDecodeError):
        if not args.list:
            raise
        sinks = {}
    if args.list:
        if not sinks:
            # Display only. Fixed-route verification still needs real nodes.
            server = os.environ.get("PULSE_SERVER", "")
            print("default" if server in ("unix:/mnt/wslg/PulseServer", "/mnt/wslg/PulseServer") else "没有")
            return
        for name, node in sinks.items():
            print(repr(name), "default" if name in defaults else "fixed candidate",
                  "instance", node["instance"], "hardware", node["hardware"] or "unreported")
        print(len(sinks), "available sink(s)")
        return
    if args.follow is not None:
        args.device = args.follow
    require(args.device in sinks and len(sinks) >= 2, "Need the selected headphones and another live output")
    require(len(defaults) == 1 and defaults[0] in sinks and defaults[0] != args.device,
            "Need an independent default output")
    require(not targets, "Close other ToneFerry playback sessions first")
    if args.fixture:
        socket = Path(os.environ["TONEFERRY_TEST_PIPEWIRE_SOCKET"])
        require(socket.is_socket() and socket.parent == Path.cwd() and
                socket == Path(os.environ["PIPEWIRE_RUNTIME_DIR"]) / os.environ["PIPEWIRE_REMOTE"] and
                set(sinks) == {"toneferry_ci", "toneferry_headphones"}, "Private fixture required")
    else:
        print(f"Selected {args.device!r}. Default {defaults[0]!r} must remain available.")
        if args.follow:
            print("Playback starts on the current default. Set BOTH outputs to a safe volume.")
        require(input("Check safe listening volume and selected headphones. Type play: ") == "play",
                "Playback not requested")
    output = Path(tempfile.mkdtemp(prefix="t10-", dir=args.binary.parent)) / "route.json"
    print(output, flush=True)
    with args.binary.open("rb") as binary:
        binary_hash = hashlib.file_digest(binary, "sha256").hexdigest()
    report = {
        "utc": datetime.now(timezone.utc).isoformat(), "mode": "virtual" if args.fixture else "manual",
        "device_hash": digest(args.device), "selected": sinks[args.device], "sink_count": len(sinks),
        "binary_sha256": binary_hash, "policy": "follow" if args.follow else "fixed",
        "events": [], "route_passed": False, "listening_confirmed": None,
    }
    try:
        with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryFile(mode="w+t") as links:
            sample = Path(tmp) / "audible.flac"
            source = Path(__file__).resolve().parents[1] / "assets/audio/sample.flac"
            loops = "35" if args.follow else ("3" if args.fixture else "8")
            subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-stream_loop", loops,
                            "-i", source, "-af", "volume=0.1", "-sample_fmt", "s16", "-c:a", "flac", sample],
                           check=True, timeout=10)
            report["sample_sha256"] = hashlib.sha256(sample.read_bytes()).hexdigest()
            if args.follow:
                report["initial"] = sinks[defaults[0]]
                follow_default(args, report, sample, defaults[0])
            else:
                monitor = subprocess.Popen(["stdbuf", "-oL", "pw-link", "-lm"], stdout=links)
                try:
                    exercise(args, report, sample, monitor)
                finally:
                    monitor.terminate()
                    monitor.wait(timeout=5)
                report["link_additions"] = check_links(links, args.device)
            report["route_passed"] = True
            if not args.fixture:
                prompt = ("Heard both switches in order without interruption? " if args.follow else
                          "Only headphones, no autoplay, audible tail? ")
                report["listening_confirmed"] = input(prompt + "Type yes: ") == "yes"
                require(report["listening_confirmed"], "Listening check failed")
    finally:
        output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
