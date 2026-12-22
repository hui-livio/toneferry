"""Synthetic T10 evidence pairs. No host audio session is required."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from check_t10_reports import check_pair


def reports(hardware="a" * 64):
    speaker = dict(id=1, instance=10, hardware=None)
    headset = dict(id=2, instance=11, hardware=hardware)
    replacement = dict(headset, instance=12)
    device, default = "b" * 64, "c" * 64
    common = dict(mode="manual", route_passed=True, listening_confirmed=True,
                  binary_sha256="d" * 64, sample_sha256="e" * 64, device_hash=device,
                  selected=headset)

    def event(phase, position, target, links, name=default):
        return dict(phase=phase, position_ms=position, target=target, links=links, defaults=[name])

    return (dict(common, policy="follow", initial=speaker, events=[
        event("initial", 300, speaker, [1, 1]),
        event("switched", 600, headset, [2, 2], device),
        event("returned", 3000, speaker, [1, 1]),
    ]), dict(common, policy="fixed", link_additions=4, events=[
        event("playing", 200, headset, [2]),
        event("detached", 450, None, []),
        event("present", 450, replacement, []),
        event("resumed", 500, replacement, [2]),
        event("finished", 16000, replacement, []),
    ]))


class EvidenceTest(unittest.TestCase):
    def test_pair_in_either_order_and_recycled_node_id(self):
        self.assertTrue(check_pair(*reports()[::-1]))
        self.assertFalse(check_pair(*reports(None)))

    def test_incompatible_reports(self):
        follow, fixed = reports()
        for change in [dict(mode="virtual"), dict(listening_confirmed=None), dict(route_passed=False),
                       dict(binary_sha256="1" * 64), dict(device_hash="2" * 64), dict(policy="follow"),
                       dict(link_additions=0), dict(events=fixed["events"][:-1])]:
            with self.subTest(change=change), self.assertRaises(ValueError):
                check_pair(follow, dict(fixed, **change))
        with self.assertRaises(ValueError):
            check_pair(follow, reports("f" * 64)[1])

    def test_contradictory_events_despite_pass_flags(self):
        for policy, index, change in [
            (0, 1, dict(links=[1, 2])), (0, 2, dict(defaults=["b" * 64])),
            (0, 1, dict(position_ms=200)), (1, 1, dict(links=[1])),
            (1, 2, dict(position_ms=451)), (1, 2, dict(links=[2])),
            (1, 3, dict(links=[])), (1, 4, dict(links=[2])),
        ]:
            pair = reports()
            pair[policy]["events"][index].update(change)
            with self.subTest(policy=policy, index=index, change=change), self.assertRaises(ValueError):
                check_pair(*pair)


if __name__ == "__main__":
    unittest.main()
