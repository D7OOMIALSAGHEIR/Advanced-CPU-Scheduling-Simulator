"""Exercise the actual simulator executable and check exact schedules."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


EXE = Path(sys.argv.pop(1)).resolve()
POLICIES = ("fcfs", "priority", "rr", "sjf", "srtf", "mlfq", "aadrr")


class SimulatorTests(unittest.TestCase):
    def invoke(self, content, *options):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "input.csv").write_text(content, encoding="ascii")
            proc = subprocess.run(
                [str(EXE), "input.csv", *options],
                cwd=root, text=True, capture_output=True, timeout=20,
            )
            trace = root / "trace.csv"
            result = root / "results.json"
            if proc.returncode != 0:
                self.assertFalse(trace.exists() or result.exists())
                return proc, [], {}
            with trace.open(newline="", encoding="ascii") as stream:
                rows = list(csv.DictReader(stream))
            return proc, rows, json.loads(result.read_text(encoding="ascii"))

    def simulate(self, content, policy, cost=0, *options):
        proc, trace, data = self.invoke(content, "--policy", policy, "--switch-cost",
                                        str(cost), *options)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stderr, "")
        s = data["summary"]
        self.assertEqual(len(trace), s["total_ticks"])
        self.assertEqual(s["completed"], len(data["processes"]))
        self.assertTrue(s["invariants_passed"])
        for i, row in enumerate(trace):
            self.assertEqual((int(row["start"]), int(row["end"])), (i, i + 1))
            self.assertIn(row["kind"], ("RUN", "IDLE", "SWITCH"))
            self.assertEqual(bool(row["pid"]), row["kind"] != "IDLE")
        for kind in ("RUN", "IDLE", "SWITCH"):
            self.assertEqual(sum(row["kind"] == kind for row in trace),
                             s[kind.lower() + "_ticks"])
        self.assertEqual(s["run_ticks"] + s["idle_ticks"] + s["switch_ticks"], s["total_ticks"])
        for p in data["processes"]:
            self.assertEqual(p["state"], "DONE")
            self.assertEqual(p["turnaround"], p["cpu_time"] + p["io_time"] + p["waiting"])
            self.assertEqual(p["response"], p["first_run"] - p["arrival"])
            self.assertEqual(p["completion"], p["arrival"] + p["turnaround"])
            self.assertEqual(p["cpu_time"], sum(row["kind"] == "RUN" and
                                                row["pid"] == str(p["pid"]) for row in trace))
        return trace, data

    def assert_schedule(self, trace, expected):
        actual = [(row["kind"], int(row["pid"] or 0)) for row in trace]
        self.assertEqual(actual, expected)

    def test_every_policy_hand_calculated(self):
        workload = "1,0,1,2\n2,1,1,1\n3,6,1,1\n"
        expected = [("RUN", 1)] * 2 + [("SWITCH", 2), ("RUN", 2)] + [
            ("IDLE", 0)] * 2 + [("SWITCH", 3), ("RUN", 3)]
        for policy in POLICIES:
            with self.subTest(policy=policy):
                trace, data = self.simulate(workload, policy, 1)
                self.assert_schedule(trace, expected)
                self.assertEqual(data["policy"].lower(), policy)
                self.assertEqual(data["summary"]["context_switches"], 2)
                p = data["processes"]
                self.assertEqual([r["waiting"] for r in p], [0, 2, 1])
                self.assertEqual([r["turnaround"] for r in p], [2, 3, 2])
                self.assertEqual([r["response"] for r in p], [0, 2, 1])
                self.assertAlmostEqual(data["summary"]["average_turnaround"], 7 / 3)

    def test_rr_arrival_at_expiry(self):
        trace, data = self.simulate("1,0,0,4\n2,2,0,2\n", "rr", 0, "--quantum", "2")
        self.assert_schedule(trace, [("RUN", p) for p in (1, 1, 2, 2, 1, 1)])
        self.assertEqual(data["policy_details"]["preemptions"], 1)
        self.assertEqual(data["summary"]["context_switches"], 2)

    def test_rr_completion_before_expiry_zero_io(self):
        trace, data = self.simulate("1,0,0,2,0,1\n2,2,0,1\n3,1,0,1\n", "rr", 0, "--quantum", "2")
        self.assert_schedule(trace, [("RUN", p) for p in (1, 1, 3, 2, 1)])
        self.assertEqual(data["policy_details"]["preemptions"], 0)
        self.assertEqual(data["processes"][0]["io_time"], 0)

    def test_srtf_arrival_and_io_during_reserved_switch(self):
        trace, data = self.simulate("1,0,0,1,1,1\n2,0,0,5\n3,2,0,1\n", "srtf", 2)
        # PID 2 remains reserved through t=2 and runs at t=3.
        expected = [("RUN", 1), ("SWITCH", 2), ("SWITCH", 2), ("RUN", 2),
                    ("SWITCH", 1), ("SWITCH", 1), ("RUN", 1),
                    ("SWITCH", 3), ("SWITCH", 3), ("RUN", 3),
                    ("SWITCH", 2), ("SWITCH", 2)] + [("RUN", 2)] * 4
        self.assert_schedule(trace, expected)
        self.assertEqual(data["summary"]["context_switches"], 4)
        self.assertEqual(data["policy_details"]["preemptions"], 1)
        self.assertEqual([p["waiting"] for p in data["processes"]], [4, 11, 7])
        self.assertEqual([p["response"] for p in data["processes"]], [0, 3, 7])

    def test_fcfs_simultaneous_returns_keep_input_order(self):
        # PID 9 is first in the file but blocks second. Both return at t=4.
        workload = "9,1,0,1,2,1\n3,0,0,1,3,1\n7,4,0,1\n8,4,0,1\n"
        trace, data = self.simulate(workload, "fcfs")
        expected = [("RUN", 3), ("RUN", 9), ("IDLE", 0), ("IDLE", 0)] + [
            ("RUN", p) for p in (7, 8, 9, 3)]
        self.assert_schedule(trace, expected)
        self.assertEqual([p["waiting"] for p in data["processes"]], [2, 3, 0, 1])

    def test_same_pid_resume_across_idle_is_free(self):
        trace, data = self.simulate("1,2,0,1,2,1\n", "rr", 3)
        self.assert_schedule(trace, [("IDLE", 0)] * 2 + [("RUN", 1)] +
                             [("IDLE", 0)] * 2 + [("RUN", 1)])
        self.assertEqual(data["summary"]["context_switches"], 0)

    def test_priority_modes_and_equal_ties(self):
        workload = "1,0,4,4\n3,1,1,1\n2,1,1,1\n"
        trace, data = self.simulate(workload, "priority")
        self.assert_schedule(trace, [("RUN", p) for p in (1, 2, 3, 1, 1, 1)])
        self.assertEqual(data["policy_details"]["preemptions"], 1)
        trace, data = self.simulate(workload, "priority", 0, "--priority-preemptive", "0")
        self.assert_schedule(trace, [("RUN", p) for p in (1, 1, 1, 1, 2, 3)])
        self.assertEqual(data["policy_details"]["preemptions"], 0)

    def test_mlfq_bottom_aging_and_boost_at_exact_boundaries(self):
        workload = "1,0,0,205\n" + "".join(f"{p},19,0,4\n" for p in range(2, 67))
        trace, data = self.simulate(workload, "mlfq")
        self.assertEqual([(row["start"], row["queue_level"], row["quantum"])
                          for row in trace[:19] if row["dispatch"] == "1"],
                         [("0", "0", "4"), ("4", "1", "6"),
                          ("10", "2", "8"), ("18", "3", "0")])
        self.assertEqual([int(row["start"]) for row in trace if row["aged"] != "0"],
                         [69, 119, 169])
        self.assertEqual([int(row["start"]) for row in trace if row["boost"] != "0"], [200, 400])
        self.assertEqual(data["policy_details"]["aging_promotions"], 3)

    def test_aadrr_logs_observed_quantum_changes(self):
        trace, data = self.simulate("1,0,0,1,0,1\n", "aadrr")
        self.assertEqual([(row["estimate"], row["quantum"], row["ready_count"]) for row in trace],
                         [("4", "4", "1"), ("3", "3", "1")])
        self.assertEqual(data["summary"]["context_switches"], 0)
        busy = "".join(f"{p},0,0,5\n" for p in range(1, 5))
        trace, _ = self.simulate(busy, "aadrr")
        self.assertEqual((trace[0]["quantum"], trace[0]["ready_count"]), ("2", "4"))

    def test_invalid_input_and_options(self):
        for source, opts, message in (
            ("", (), "empty"),
            ("1,0,0,1\n1,0,0,2\n", (), "duplicate"),
            ("1,0,0,-1\n", (), "field"),
            ("1,0,0,1,2\n", (), "expected pid"),
            ("1,0,0,1\n", ("--policy", "invalid"), "unknown policy"),
            ("1,0,0,1\n", ("--quantum", "0"), "invalid value"),
            ("1,0,0,1\n", ("--priority-preemptive", "2"), "invalid value"),
            ("1,0,0,2\n", ("--tick-limit", "1"), "tick limit"),
        ):
            with self.subTest(message=message):
                proc, _, _ = self.invoke(source, *opts)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(message, proc.stderr.lower())

    def test_tick_limit_accepts_completion_at_boundary(self):
        trace, _ = self.simulate("1,0,0,2\n", "aadrr", 0, "--tick-limit", "2")
        self.assert_schedule(trace, [("RUN", 1), ("RUN", 1)])


if __name__ == "__main__":
    unittest.main(verbosity=2)
