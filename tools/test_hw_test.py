"""Checks tools/hw_test.py against simulated nodes (tools/fake_mesh.py):
every test passes on a healthy mesh, and each fault is caught by the test
meant to catch it. Run: python3 tools/test_hw_test.py"""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import hw_test  # noqa: E402
from fake_mesh import FakeMesh  # noqa: E402

ALL = set(hw_test.ORDER)


def run_fake(names=ALL, **faults):
    firmware = faults.pop("firmware", "0.16.0")
    mesh = FakeMesh(firmware=firmware, **faults)
    pa, pb = mesh.port("ana", "test"), mesh.port("mika", "test")
    log = os.path.join(tempfile.mkdtemp(), "console.log")
    a = hw_test.Node("A", pa, log, speed=0.02)
    b = hw_test.Node("B", pb, log, speed=0.02)
    try:
        a.start(patience=1)
        b.start(patience=1)
        return {r["name"]: r for r in hw_test.run(a, b, set(names) | {"status"}, out=lambda *_: None)}
    finally:
        a.close()
        b.close()


class HealthyMesh(unittest.TestCase):
    def test_everything_passes(self):
        results = run_fake()
        bad = {n: r["why"] for n, r in results.items() if r["state"] != "PASS"}
        self.assertEqual(bad, {})
        self.assertEqual(list(results), hw_test.ORDER)

    def test_every_test_is_in_the_order(self):
        self.assertEqual(sorted(t["name"] for t in hw_test.TESTS), sorted(hw_test.ORDER))

    def test_slow_tests_are_marked(self):
        slow = {t["name"] for t in hw_test.TESTS if t["slow"]}
        self.assertEqual(slow, {"restart", "mesh_time", "sos"})

    def test_list_and_bad_names(self):
        self.assertEqual(hw_test.main(["--list"]), 0)
        with self.assertRaises(SystemExit):
            hw_test.main(["--fake", "--only", "nosuchtest"])

    def test_main_with_fake_and_report(self):
        d = tempfile.mkdtemp()
        report = os.path.join(d, "r.json")
        code = hw_test.main(["--fake", "--only", "direct,board", "--log-dir", d, "--report", report])
        self.assertEqual(code, 0)
        import json
        with open(report, encoding="utf-8") as f:
            data = json.load(f)
        self.assertEqual([r["name"] for r in data["results"]], ["status", "direct", "board"])
        self.assertTrue(os.listdir(d))


class Faults(unittest.TestCase):
    def check_fails(self, test, **fault):
        results = run_fake({test}, **fault)
        self.assertIn(results[test]["state"], ("FAIL",), results[test])
        return results[test]["why"]

    def test_old_firmware_stops_everything(self):
        results = run_fake(firmware="0.13.0")
        self.assertEqual(list(results), ["status"])
        self.assertIn("need 0.13.1", results["status"]["why"])

    def test_different_protocol(self):
        self.assertIn("protocol", self.check_fails("status", protocol_b=3))

    def test_no_api_answer(self):
        with self.assertRaises(hw_test.TestError):
            run_fake({"direct"}, silent_api=True)

    def test_failed_delivery(self):
        self.assertIn("failed", self.check_fails("direct", drop_delivery=True))

    def test_changed_text(self):
        self.check_fails("long", corrupt=True)
        self.check_fails("unicode", corrupt=True)

    def test_unencrypted(self):
        self.assertIn("unencrypted", self.check_fails("encryption", plain_dm=True))

    def test_important_mark_lost(self):
        self.check_fails("important", lose_importance=True)

    def test_trace_and_range_lost(self):
        self.check_fails("trace", lose_traces=True)
        self.check_fails("range", lose_traces=True)

    def test_block_ignored(self):
        self.assertIn("blocked", self.check_fails("block", block_ignored=True))

    def test_admin_list_ignored(self):
        self.assertIn("although", self.check_fails("admin", admin_ignores_list=True))

    def test_quick_list_not_saved(self):
        self.assertIn("came back", self.check_fails("quick", quick_not_saved=True))

    def test_quick_sent_event_missing(self):
        self.assertIn("quickSent", self.check_fails("quick", quick_no_event=True))

    def test_quick_message_lost(self):
        self.assertIn("quick message", self.check_fails("quick", quick_lost=True))

    def test_quick_skipped_on_older_firmware(self):
        results = run_fake({"quick", "restart"}, firmware="0.13.1")
        self.assertEqual(results["quick"]["state"], "SKIP")
        self.assertEqual(results["restart"]["state"], "PASS")

    def test_quick_list_lost_on_restart(self):
        self.assertIn("quick messages", self.check_fails("restart", quick_not_kept=True))

    def test_waypoint_lost(self):
        self.assertIn("waypoint at B", self.check_fails("waypoint", wp_lost=True))

    def test_waypoint_deletion_lost(self):
        self.assertIn("deletion", self.check_fails("waypoint", wp_no_delete=True))

    def test_neighbour_answer_missing(self):
        self.assertIn("neighbour list", self.check_fails("nbinfo", nb_silent=True))

    def test_neighbour_question_answered_twice(self):
        self.assertIn("twice", self.check_fails("nbinfo", nb_no_guard=True))

    def test_v15_tests_skip_on_older_firmware(self):
        results = run_fake({"waypoint", "nbinfo"}, firmware="0.14.0")
        self.assertEqual(results["waypoint"]["state"], "SKIP")
        self.assertEqual(results["nbinfo"]["state"], "SKIP")

    def test_waypoint_lost_on_restart(self):
        self.assertIn("waypoint was not kept", self.check_fails("restart", wp_not_kept=True))

    def test_packet_log_misses_received_message(self):
        self.assertIn("B's log lacks the received message", self.check_fails("packetlog", log_missing_rx=True))

    def test_packet_log_keeps_entries_while_off(self):
        self.assertIn("kept entries while off", self.check_fails("packetlog", log_off_ignored=True))

    def test_packet_log_clear_ignored(self):
        self.assertIn("nothing lost", self.check_fails("packetlog", log_not_cleared=True))

    def test_packet_log_skips_on_older_firmware(self):
        results = run_fake({"packetlog"}, firmware="0.15.0")
        self.assertEqual(results["packetlog"]["state"], "SKIP")

    def test_packet_log_pages_through_a_full_ring(self):
        mesh = FakeMesh()
        pa, pb = mesh.port("ana", "test"), mesh.port("mika", "test")
        a = hw_test.Node("A", pa, speed=0.02)
        try:
            a.start(patience=1)
            node = mesh.order[0]
            for i in range(30):
                node.log_packet("T", "DATA", 500 + i, node.address, "svet")
            entries, lost = hw_test.log_since(a, 0)
            self.assertEqual([e["seq"] for e in entries], list(range(1, 31)))
            self.assertEqual(lost, 0)
            for i in range(40):
                node.log_packet("T", "DATA", 600 + i, node.address, "svet")
            entries, lost = hw_test.log_since(a, 5)
            self.assertEqual(lost, 70 - 48 - 5)
            self.assertEqual(len(entries), 48)
        finally:
            a.close()

    def test_no_mesh_time(self):
        results = run_fake({"restart", "mesh_time"}, no_mesh_time=True)
        self.assertEqual(results["restart"]["state"], "PASS")
        self.assertEqual(results["mesh_time"]["state"], "FAIL")

    def test_mesh_time_skips_when_b_has_phone_time(self):
        mesh = FakeMesh()
        pa, pb = mesh.port("ana", "test"), mesh.port("mika", "test")
        a, b = hw_test.Node("A", pa, speed=0.02), hw_test.Node("B", pb, speed=0.02)
        try:
            a.start(patience=1)
            b.start(patience=1)
            b.ok("setTime", unix=1797336000)
            r = hw_test.run(a, b, {"status", "mesh_time"}, out=lambda *_: None)
            self.assertEqual(r[-1]["state"], "SKIP")
        finally:
            a.close()
            b.close()


class Helpers(unittest.TestCase):
    def test_versions(self):
        self.assertEqual(hw_test.version_tuple("0.13.1"), (0, 13, 1))
        self.assertEqual(hw_test.version_tuple("0.14"), (0, 14, 0))
        self.assertEqual(hw_test.version_tuple("1.0.0-beta2"), (1, 0, 0))
        self.assertTrue(hw_test.version_tuple("0.13.10") > hw_test.version_tuple("0.13.9"))


if __name__ == "__main__":
    unittest.main()
