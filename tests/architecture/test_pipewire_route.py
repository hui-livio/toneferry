"""T10 fixed routes must exclude display fallbacks and speaker links."""

from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import check_pipewire_route as route


class PipeWireRouteTest(unittest.TestCase):
    def invoke(self, server, graph, *args):
        output = StringIO()
        with (
            patch.dict(os.environ, {"PULSE_SERVER": server}),
            patch.object(sys, "argv", ["probe", "unused", *args]),
            patch.object(subprocess, "check_output", return_value=graph,
                         side_effect=graph if isinstance(graph, Exception) else None),
            patch.object(subprocess, "Popen", side_effect=AssertionError("unexpected playback")),
            redirect_stdout(output),
        ):
            route.main()
        return output.getvalue()

    def test_empty_or_unavailable_inventory(self):
        for server, label in [
            ("unix:/mnt/wslg/PulseServer", "default"),
            ("/mnt/wslg/PulseServer", "default"),
            ("unix:/mnt/wslg/PulseServer.backup", "没有"),
            ("unix:/run/user/1000/pulse/native", "没有"),
            ("", "没有"),
        ]:
            for graph in ("[]", FileNotFoundError(), subprocess.TimeoutExpired("pw-dump", 5), "invalid"):
                with self.subTest(server=server, graph=graph):
                    self.assertEqual(self.invoke(server, graph, "--list"), label + "\n")

    def test_real_output_takes_priority(self):
        graph = json.dumps([{"id": 4, "type": "PipeWire:Interface:Node", "info": {"props": {
            "media.class": "Audio/Sink", "node.name": "headphones", "object.serial": 42,
        }}}])
        listing = self.invoke("/mnt/wslg/PulseServer", graph, "--list")
        self.assertIn("'headphones' fixed candidate", listing)
        self.assertIn("1 available sink(s)", listing)
        self.assertNotIn("default", listing)

    def test_fixed_route_requires_live_inventory(self):
        server = "unix:/mnt/wslg/PulseServer"
        with self.assertRaisesRegex(RuntimeError, "Need the selected headphones"):
            self.invoke(server, "[]", "--device", "default")
        with self.assertRaisesRegex(FileNotFoundError, "missing pw-dump"):
            self.invoke(server, FileNotFoundError("missing pw-dump"), "--device", "default")

    def test_exclusive_route_across_reconnection(self):
        def graph(instance, *targets):
            def node(index, name, **props):
                return {"id": index, "type": "PipeWire:Interface:Node",
                        "info": {"props": {"node.name": name, **props}}}

            objects = [
                node(1, "ToneFerry"), node(2, "other"),
                node(3, "speaker", **{"media.class": "Audio/Sink", "object.serial": 30}),
                {"id": 5, "type": "PipeWire:Interface:Metadata", "props": {"metadata.name": "default"},
                 "metadata": [{"key": "default.audio.sink", "subject": 0, "value": {"name": "speaker"}}]},
            ]
            if instance:
                objects.append(node(4, "headphones", **{"media.class": "Audio/Sink", "object.serial": instance}))
            # Unrelated playback on the default sink must not count as a ToneFerry link.
            for index, (source, target) in enumerate([(2, 3), *((1, t) for t in targets)], 6):
                objects.append({"id": index, "type": "PipeWire:Interface:Link",
                                "info": {"output-node-id": source, "input-node-id": target}})
            return json.dumps(objects)

        def run(playing, detached, present, resumed):
            frames = [graph(40), playing, detached, present, graph(41), resumed, graph(41)]
            args = SimpleNamespace(device="headphones", binary="unused", fixture=True)
            report = {"selected": {"id": 4, "instance": 40, "hardware": None}, "events": []}
            player = Mock(stdin=StringIO(), stdout=StringIO(
                "T10 playing 100\nT10 detached 150\nT10 present 150\nT10 resumed 200\nT10 finished 7200\n"))
            player.wait.return_value = 0
            with (
                patch.object(subprocess, "check_output", side_effect=frames),
                patch.object(subprocess, "Popen", return_value=player),
                patch.object(Path, "touch"),
                patch.object(route.time, "sleep"),
            ):
                route.exercise(args, report, Path("unused"), Mock(poll=lambda: None))
            self.assertEqual(player.stdin.getvalue(), "resume\n")

        clean = dict(playing=graph(40, 4, 4), detached=graph(None), present=graph(41), resumed=graph(41, 4))
        run(**clean)
        for phase, frame, error in [
            ("playing", graph(40, 4, 3), "Unexpected playback route"),
            ("detached", graph(None, 3), "Fixed route was not released"),
            ("present", graph(41, 4), "Playback restarted without permission"),
            ("resumed", graph(41, 3), "Unexpected playback route"),
        ]:
            with self.subTest(phase=phase), self.assertRaisesRegex(RuntimeError, error):
                run(**{**clean, phase: frame})

    def test_bluetooth_reconnect_rechecks_identity_before_resume(self):
        name = "bluez_output.test"
        args = SimpleNamespace(device=name, binary="unused", fixture=False)
        original = {"id": 4, "instance": 40, "hardware": route.digest("headset")}
        replacement = dict(original, instance=41)
        different = dict(replacement, hardware=route.digest("other headset"))

        def snapshot(device, *links):
            sinks = {"speaker": {"id": 3}}
            if device:
                sinks[name] = device
            return sinks, list(links), ["speaker"]

        # A node can change again while the operator confirms the reconnect.
        for present, recheck, reason in [
            (different, None, "Hardware identity changed"),
            (original, None, "Missing node replacement"),
            (replacement, snapshot(different), "Route changed before explicit resume"),
            (replacement, snapshot(replacement, 3), "Route changed before explicit resume"),
        ]:
            frames = [snapshot(original), snapshot(original, 4), snapshot(None), snapshot(present)]
            if recheck:
                frames.append(recheck)
            report = {"selected": original, "events": []}
            player = Mock(stdin=StringIO(), stdout=StringIO(
                "T10 playing 100\nT10 detached 150\nT10 present 150\n"))
            player.poll.return_value = None
            with (
                self.subTest(present=present, recheck=recheck),
                patch.object(route, "inventory", side_effect=frames),
                patch.object(subprocess, "Popen", return_value=player),
                patch("builtins.input", return_value="resume") as confirm,
                redirect_stdout(StringIO()),
            ):
                with self.assertRaisesRegex(RuntimeError, reason):
                    route.exercise(args, report, Path("unused"), Mock(poll=lambda: None))
                self.assertEqual(confirm.call_count, int(recheck is not None))
                self.assertEqual(player.stdin.getvalue(), "")
                player.kill.assert_called_once()

    def test_follow_rejects_stale_or_mixed_links_after_policy_change(self):
        sinks = {"speaker": {"id": 3}, "headphones": {"id": 4}}
        args = SimpleNamespace(follow="headphones", binary="unused", fixture=True)
        for targets in ([], [3], [3, 4]):
            report = {"events": [], "initial": sinks["speaker"], "selected": sinks["headphones"]}
            frames = [(sinks, [3], ["speaker"]), (sinks, targets, ["headphones"])]
            with (
                self.subTest(targets=targets),
                patch.object(route, "inventory", side_effect=frames),
                patch.object(Path, "touch"),
                patch.object(subprocess, "Popen") as launch,
            ):
                player = launch.return_value.__enter__.return_value
                player.stdout = StringIO("T10 initial 300\nT10 switched 600\n")
                player.poll.return_value = None
                with self.assertRaisesRegex(RuntimeError, "Playback links do not match"):
                    route.follow_default(args, report, Path("unused"), "speaker")
                player.kill.assert_called_once()
                self.assertEqual(report["events"][-1]["links"], targets)

    def test_transient_speaker_link_between_snapshots(self):
        log = ("*ToneFerry:output_FL\n+  |-> headphones:playback_FL\n"
               "*ToneFerry:output_FR\n+  |-> headphones:playback_FR\n")
        self.assertEqual(route.check_links(StringIO(log), "headphones"), 2)
        transient = "+  |-> speaker:playback_FR\n-  |-> speaker:playback_FR\n"
        with self.assertRaisesRegex(RuntimeError, "Unexpected output link"):
            route.check_links(StringIO(log + transient), "headphones")

    def test_installed_desktop_stream_identity_and_stereo_links(self):
        def check(*, pid=31, state="running", target=109, flags=None, **edge):
            player = {"client.id": 2, "node.name": "ToneFerry", "object.serial": 51, "target.object": target,
                      "node.dont-fallback": True, "node.dont-reconnect": True, "node.dont-move": True}
            player.update(flags or {})
            sink = {"node.name": "phones", "media.class": "Audio/Sink", "object.serial": 109}
            graph = [
                {"id": 1, "type": "pw:Node", "info": {"props": player, "state": state}},
                {"id": 2, "type": "pw:Client", "info": {"props": {"pipewire.sec.pid": pid}}},
                {"id": 3, "type": "pw:Node", "info": {"props": sink}},
            ]
            for channel in range(2):
                link = {"output-node-id": 1, "input-node-id": 3, "state": "active",
                        "output-port-id": 10 + channel, "input-port-id": 20 + channel}
                if channel:
                    link.update(edge)
                graph.append({"id": 4 + channel, "type": "pw:Link", "info": link})
            return route.check_desktop_stream(graph, 31, "phones", fixed=True)

        self.assertEqual(check(), 51)
        for change in ({"pid": 32}, {"state": "idle"}, {"target": 3}, {"target": 108},
                       {"input-node-id": 6}, {"input-port-id": 20}, {"output-port-id": 10},
                       *({"flags": {"node.dont-" + key: False}} for key in ("fallback", "reconnect", "move"))):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                check(**change)


if __name__ == "__main__":
    unittest.main()
