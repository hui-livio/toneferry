"""Exercise the virtual sink probe without a desktop or audio device."""

import os
import struct
import time
import unittest

from arch_first_pcm import first_signal, summary


class FirstPcmTest(unittest.TestCase):
    def setUp(self):
        self.reader, self.writer = os.pipe()
        self.addCleanup(os.close, self.reader)
        self.addCleanup(os.close, self.writer)

    def test_silence_and_subthreshold_noise_time_out(self):
        os.write(self.writer, bytes(256) + struct.pack("<hh", 31, -31))
        with self.assertRaises(TimeoutError):
            first_signal(self.reader, time.monotonic(), timeout=0.02)

    def test_incomplete_stereo_frame_does_not_count(self):
        os.write(self.writer, struct.pack("<h", 100))
        with self.assertRaises(TimeoutError):
            first_signal(self.reader, time.monotonic(), timeout=0.02)

    def test_negative_right_channel_after_silence(self):
        os.write(self.writer, bytes(256) + struct.pack("<hh", 0, -32))
        self.assertGreaterEqual(first_signal(self.reader, time.monotonic()), 0)

    def test_nearest_rank_preserves_observation_order(self):
        values = list(range(30, 0, -1))
        result = summary(values)
        self.assertEqual(result["p95_ms"], 29)
        self.assertEqual(result["median_ms"], 15.5)
        self.assertEqual(result["raw_ms"][0], 30)


if __name__ == "__main__":
    unittest.main()
