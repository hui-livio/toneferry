"""Regression checks for offline continuous playback evidence."""

import unittest

from arch_stability import validate, WINDOW


def timeline(seconds=61):
    yield dict(event="package", package_sha256="pkg", desktop_sha256="app",
               fixture_sha256="sample", seconds=seconds)
    for index, second in enumerate(range(0, seconds, 30)):
        yield dict(event="progress" if index else "start", sequence=index, switches=second,
                   pid=27, start_ticks=10, monotonic_ns=second * 10**9,
                   boot_ns=second * 10**9, utc_ns=second * 10**9)
    yield dict(event="end", sequence=index + 1, switches=seconds, pid=27, start_ticks=10,
               monotonic_ns=seconds * 10**9, boot_ns=seconds * 10**9, utc_ns=seconds * 10**9)
    yield dict(event="clean_exit")


def replay(rows):
    return validate(rows, "pkg", "app", "sample")


class StabilityTest(unittest.TestCase):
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
