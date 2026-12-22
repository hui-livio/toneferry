"""T10 device discovery must keep display fallbacks out of fixed routes."""

from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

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


if __name__ == "__main__":
    unittest.main()
