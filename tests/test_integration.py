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

    # Priority, I/O return preempts a lower-priority process, switch cost 0.
    # P1(arr 0, prio 1, cpu 2, io 3, cpu 2)  P2(arr 0, prio 5, cpu 6)
    #   t=0    : P1 and P2 arrive, P1 (prio 1) wins -> first dispatch, free
    #   t=0-2  : P1 runs its first burst
    #   t=2    : P1 blocks until 2+3=5 -> P2 dispatched (switch #1)
    #   t=2-5  : P2 runs 3 ticks (3 left)
    #   t=5    : P1 returns, prio 1 < 5 -> preempt P2 (preemption #1),
    #            P1 dispatched (switch #2), P2 READY again since t=5
    #   t=5-7  : P1 runs its last burst, done at 7
    #   t=7    : P2 dispatched (switch #3), runs 7-10, done at 10
    # Expected Gantt: 11 222 11 222
    # Waiting: P1 = 0 (ran at 0 and at its return at 5)
    #          P2 = (2-0) + (7-5) = 4
    # Turnaround: P1 = 7 = 4 cpu + 3 io + 0, P2 = 10 = 6 cpu + 4 wait
    def test_priority_io_return_preempts(self):
        trace, data = self.simulate("1,0,1,2,3,2\n2,0,5,6\n", "priority")
        self.assert_schedule(trace, [("RUN", p) for p in (1, 1, 2, 2, 2, 1, 1, 2, 2, 2)])
        self.assertEqual(data["policy_details"]["preemptions"], 1)
        self.assertEqual(data["summary"]["context_switches"], 3)
        p = data["processes"]
        self.assertEqual([r["waiting"] for r in p], [0, 4])
        self.assertEqual([r["turnaround"] for r in p], [7, 10])
        self.assertEqual(p[0]["io_time"], 3)

    # Priority, preemptive, switch cost 2.
    # P1(arr 0, prio 4, cpu 5)  P2(arr 1, prio 1, cpu 2)  P3(arr 2, prio 0, cpu 1)
    #   t=0      : P1 first dispatch (free), RUN P1 (4 left)
    #   t=1      : P2 arrives, 1 < 4 -> preempt P1 (preemption #1), P1 READY at 1
    #              dispatch P2 (switch #1): SWITCH 2 at t=1,2
    #   t=2      : P3 (prio 0) arrives, but P2 is reserved and cannot be
    #              preempted before its first RUN tick -> SWITCH 2 continues
    #   t=3      : RUN P2 (1 left)
    #   t=4      : P3 0 < 1 -> preempt P2 (preemption #2), P2 READY at 4
    #              dispatch P3 (switch #2): SWITCH 3 at t=4,5; RUN P3 at t=6
    #   t=7      : P3 done. READY = P1(4), P2(1) -> P2 (switch #3)
    #              SWITCH 2 at t=7,8; RUN P2 at t=9, done at 10
    #   t=10     : P1 (switch #4): SWITCH 1 at t=10,11; RUN P1 t=12-15, done at 16
    # Expected: R1 S2 S2 R2 S3 S3 R3 S2 S2 R2 S1 S1 R1 R1 R1 R1  (16 ticks)
    # Waiting:  P1 = 12-1 = 11              response 0-0 = 0
    #           P2 = (3-1) + (9-4) = 7      response 3-1 = 2
    #           P3 = 6-2 = 4                response 6-2 = 4
    # Turnaround: P1 = 16 = 5+11, P2 = 9 = 2+7, P3 = 5 = 1+4
    def test_priority_preemption_with_switch_cost(self):
        trace, data = self.simulate("1,0,4,5\n2,1,1,2\n3,2,0,1\n", "priority", 2)
        expected = [("RUN", 1), ("SWITCH", 2), ("SWITCH", 2), ("RUN", 2),
                    ("SWITCH", 3), ("SWITCH", 3), ("RUN", 3),
                    ("SWITCH", 2), ("SWITCH", 2), ("RUN", 2),
                    ("SWITCH", 1), ("SWITCH", 1)] + [("RUN", 1)] * 4
        self.assert_schedule(trace, expected)
        self.assertEqual(data["summary"]["context_switches"], 4)
        self.assertEqual(data["summary"]["switch_ticks"], 8)
        self.assertEqual(data["policy_details"]["preemptions"], 2)
        p = data["processes"]
        self.assertEqual([r["waiting"] for r in p], [11, 7, 4])
        self.assertEqual([r["response"] for r in p], [0, 2, 4])
        self.assertEqual([r["turnaround"] for r in p], [16, 9, 5])

    # Priority starvation, no aging, switch cost 0.
    # P1(arr 1, prio 9, cpu 2) is short but low priority.
    # P2..P7 (prio 1, cpu 10) arrive at 0, 10, 20, 30, 40, 50: each one
    # arrives exactly when the previous one finishes.
    #   t=0-10  : P2 runs (P1 arrives at 1, prio 9 > 1 -> no preemption)
    #   t=10    : P2 done, P3 arrives -> READY = P1(9), P3(1) -> P3 wins
    #   ...       same at t=20 (P4), 30 (P5), 40 (P6), 50 (P7)
    #   t=60    : nothing better left -> P1 finally runs t=60-62
    # Expected Gantt: 2x10 3x10 4x10 5x10 6x10 7x10 1x2, 6 switches, 0 preemptions
    # P1: waiting = response = max continuous ready wait = 60-1 = 59
    # P2..P7: waiting 0. Excessive wait is strictly "> threshold", so
    # threshold 58 -> 1 excessive process, threshold 59 -> 0.
    def test_priority_starvation_without_aging(self):
        workload = "1,1,9,2\n" + "".join(f"{p},{10 * (p - 2)},1,10\n" for p in range(2, 8))
        trace, data = self.simulate(workload, "priority", 0, "--starvation-threshold", "58")
        self.assert_schedule(trace, [("RUN", p) for p in range(2, 8) for _ in range(10)] +
                             [("RUN", 1)] * 2)
        self.assertEqual(data["policy_details"]["preemptions"], 0)
        self.assertEqual(data["summary"]["context_switches"], 6)
        p = data["processes"]
        self.assertEqual((p[0]["waiting"], p[0]["response"]), (59, 59))
        self.assertEqual(p[0]["max_continuous_ready_wait"], 59)
        self.assertTrue(p[0]["excessive_wait"])
        self.assertEqual([r["waiting"] for r in p[1:]], [0] * 6)
        self.assertEqual(data["summary"]["max_continuous_ready_wait"], 59)
        self.assertEqual(data["summary"]["excessive_wait_processes"], 1)
        _, data = self.simulate(workload, "priority", 0, "--starvation-threshold", "59")
        self.assertEqual(data["summary"]["excessive_wait_processes"], 0)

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
