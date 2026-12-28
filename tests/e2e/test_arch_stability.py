"""Regression checks for offline continuous playback evidence."""

from contextlib import redirect_stdout
import io
import json
import os
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import arch_stability
from arch_stability import MAX_GAP, validate, WINDOW


def timeline(seconds=61):
    yield dict(event="package", package_sha256="pkg", desktop_sha256="app",
               fixture_sha256="sample", seconds=seconds, utc_ns=0)
    for index, second in enumerate(range(0, seconds, 30)):
        yield dict(event="progress" if index else "start", sequence=index, switches=second,
                   pid=27, start_ticks=10, monotonic_ns=second * 10**9,
                   boot_ns=second * 10**9, utc_ns=second * 10**9)
    yield dict(event="end", sequence=index + 1, switches=seconds, pid=27, start_ticks=10,
               monotonic_ns=seconds * 10**9, boot_ns=seconds * 10**9, utc_ns=seconds * 10**9)
    yield dict(event="clean_exit", utc_ns=seconds * 10**9)


def replay(rows):
    return validate(rows, "pkg", "app", "sample")


def status(rows, now):
    with patch("arch_stability.time.time_ns", return_value=now):
        return validate(rows, "pkg", "app", "sample", status=True)


class StabilityTest(unittest.TestCase):
    def test_status_never_completes_a_partial_run(self):
        rows = list(timeline())
        for length, phase, elapsed in ((1, "starting", 0), (2, "observing", 0),
                                       (3, "observing", 30), (5, "finishing", 61)):
            with self.subTest(phase=phase, elapsed=elapsed):
                prefix = rows[:length]
                result = status(prefix, (elapsed + MAX_GAP) * 10**9)
                self.assertEqual(result["status"], phase)
                self.assertEqual(result["observed_seconds"], elapsed)
                self.assertEqual(result["switches"], elapsed)
                self.assertFalse(result["window_reached"])
                with self.assertRaises(AssertionError):
                    replay(prefix)
                with self.assertRaisesRegex(AssertionError, "stale"):
                    status(prefix, (elapsed + MAX_GAP) * 10**9 + 1)
        self.assertEqual(status(rows, WINDOW * 10**9)["status"], "complete")
        long_run = list(timeline(WINDOW))
        self.assertFalse(status(long_run[:-1], WINDOW * 10**9)["window_reached"])
        self.assertTrue(status(long_run, WINDOW * 10**9)["window_reached"])

    def test_status_rejects_failures_and_invalid_prefixes(self):
        rows = list(timeline())
        early_end = dict(rows[-2], sequence=2, monotonic_ns=60 * 10**9, boot_ns=60 * 10**9)
        for invalid in (rows[:2] + [dict(event="failed")], rows[:-1] + [dict(event="failed")],
                        rows[:-1] + [None], rows + rows, rows[:2] + rows[3:4],
                        rows[:2] + [dict(rows[2], pid=55)], rows[:2] + [dict(rows[2], switches=0)],
                        rows[:3] + [early_end]):
            with self.assertRaises(AssertionError):
                status(invalid, 61 * 10**9)
        with self.assertRaises(AssertionError):
            status(rows[:3], 29 * 10**9)

    @unittest.skipUnless(os.path.isfile("/proc/self/stat"), "requires Linux process information")
    def test_worker_stops_at_first_invalid_sample(self):
        def play(launcher, sample, home, observe):
            process = SimpleNamespace(pid=os.getpid(), poll=lambda: None)
            observe("start", process, 0)
            observe("progress", process, 1)
            self.fail("worker continued after a broken timeline")

        for elapsed, boot, reason in ((30, 31, "host suspended"), (46, 46, "observation gap")):
            output = io.StringIO()
            with (self.subTest(reason=reason), patch("arch_stability.exercise", play),
                  patch("arch_stability.Path.samefile", return_value=True), redirect_stdout(output),
                  patch("arch_stability.time.monotonic_ns", side_effect=[0, elapsed * 10**9]),
                  patch("arch_stability.time.clock_gettime_ns", side_effect=[0, boot * 10**9]),
                  self.assertRaisesRegex(AssertionError, reason)):
                arch_stability.worker()
            self.assertEqual([json.loads(line)["event"] for line in output.getvalue().splitlines()],
                             ["start", "progress"])

    def test_window(self):
        self.assertFalse(replay(timeline())["window_reached"])
        self.assertFalse(replay(timeline(WINDOW - 1))["window_reached"])
        self.assertTrue(replay(timeline(WINDOW))["window_reached"])

    def test_interruption(self):
        rows = list(timeline())
        for invalid in (rows[:-2], rows[:-1], rows + rows, rows[:2] + rows[3:],
                        rows[:2] + [dict(event="failed")]):
            with self.assertRaises(AssertionError):
                replay(invalid)

    def test_identity_and_progress(self):
        for index, changes in (
            (0, dict(package_sha256="old")), (0, dict(desktop_sha256="other")),
            (0, dict(fixture_sha256="other")), (0, dict(seconds=62)),
            (2, dict(pid=28)), (2, dict(start_ticks=11)), (2, dict(switches=0)),
            (2, dict(sequence=True)), (2, dict(switches=1.5)), (1, dict(pid=0)),
            (2, dict(boot_ns=31 * 10**9)), (2, dict(utc_ns=-1)),
            (2, dict(monotonic_ns=46 * 10**9, boot_ns=46 * 10**9)),
        ):
            with self.subTest(changes=changes), self.assertRaises(AssertionError):
                rows = list(timeline())
                rows[index].update(changes)
                replay(rows)

    def test_wall_clock_jump_does_not_extend_window(self):
        rows = list(timeline())
        rows[-2]["utc_ns"] += WINDOW * 10**9
        self.assertFalse(replay(rows)["window_reached"])


if __name__ == "__main__":
    unittest.main()
