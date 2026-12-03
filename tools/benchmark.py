"""Replay fixed workloads across all policies and verify the saved evidence."""
import argparse
from collections import Counter
import csv
import hashlib
import json
import math
from pathlib import Path
import subprocess
import sys

from workloads import ROOT, SEEDS, PHASE_CHANGE

POLICIES = ("fcfs", "priority", "rr", "sjf", "srtf", "mlfq", "aadrr")
SWITCH_COST = 1
RR_QUANTUM = 4
TICK_LIMIT = 1_000_000
WAIT_THRESHOLD = 50
SETTINGS = {
    "fcfs": "FIFO",
    "priority": "preemptive=1",
    "rr": f"quantum={RR_QUANTUM}",
    "sjf": "trace-known next burst",
    "srtf": "trace-known remaining burst",
    "mlfq": "q0=2..4;q1=4..8;q2=8..16;q3=FCFS;age=50;boost=200;estimate_initial=4",
    "aadrr": "rank=10*burst+5*priority;DTQ=median remaining burst per cycle;finish if rem<=DTQ+sqrt(DTQ)",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_csv(path, rows):
    if not rows:
        raise ValueError(f"no data for {path}")
    with path.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def require(condition, description):
    if not condition:
        raise ValueError(f"benchmark verification failed: {description}")


def read_service(path):
    expected = {}
    for line in path.read_text(encoding="ascii").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        pid, _, _, *bursts = map(int, line.split(","))
        expected[pid] = (sum(bursts[::2]), sum(bursts[1::2]))
    return expected


def validate(path, result, config, expected, policy):
    stats = result["summary"]
    totals = Counter()
    service = Counter()
    dispatches = []
    new_quanta = []
    boosts = aged = 0
    in_switch_for = None
    with path.open(newline="", encoding="ascii") as stream:
        for i, row in enumerate(csv.DictReader(stream)):
            require((int(row["start"]), int(row["end"])) == (i, i + 1), "continuous tick order")
            kind = row["kind"]
            require(kind in ("RUN", "IDLE", "SWITCH"), "known interval type")
            pid = int(row["pid"] or 0)
            require(pid == 0 if kind == "IDLE" else pid in expected, "valid interval PID")
            totals[kind] += 1
            if row["dispatch"] == "1":
                dispatches.append(pid)
                if policy == "aadrr":
                    q = int(row["quantum"])
                    estimate = int(row["estimate"])
                    count = int(row["ready_count"])
                    # estimate = cycle DTQ; slice is the DTQ, or the whole remaining
                    # burst when it fits in DTQ + floor(sqrt(DTQ)) (paper's rule).
                    limit = estimate + math.isqrt(estimate)
                    require(count >= 1 and estimate >= 1 and 1 <= q <= limit,
                            "AADRR decision rule")
                    new_quanta.append({"time": i, "pid": pid, "quantum": q,
                                       "estimate": estimate, "ready_count": count})
            if kind == "SWITCH":
                if in_switch_for is None:
                    require(row["dispatch"] == "1", "switch starts at dispatch")
                    in_switch_for = pid
                require(pid == in_switch_for, "switch target stays reserved")
            elif in_switch_for is not None:
                require(kind == "RUN" and pid == in_switch_for, "reserved PID runs next")
                in_switch_for = None
            if kind == "RUN":
                service[pid] += 1
            boosts += int(row["boost"])
            aged += int(row["aged"])
    require(in_switch_for is None, "no unfinished switch")
    require(sum(totals.values()) == stats["total_ticks"], "total ticks")
    for kind in ("RUN", "IDLE", "SWITCH"):
        require(totals[kind] == stats[kind.lower() + "_ticks"], f"{kind} accounting")
    require(sum(a != b for a, b in zip(dispatches, dispatches[1:])) ==
            stats["context_switches"], "switch count")
    require(totals["SWITCH"] == stats["context_switches"] * config["switch_cost"], "switch cost")
    details = result["policy_details"]
    require((len(dispatches), boosts, aged) ==
            (details["dispatches"], details["boosts"], details["aging_promotions"]),
            "policy counters")
    if policy == "aadrr":
        require(len(new_quanta) == len(dispatches), "one logged decision per dispatch")
    require(stats["invariants_passed"] and stats["completed"] == len(expected), "finished")
    procs = result["processes"]
    require({p["pid"] for p in procs} == set(expected) and len(procs) == len(expected), "process set")
    ratios = []
    for p in procs:
        pid = p["pid"]
        require(p["state"] == "DONE", "DONE process state")
        require((p["cpu_time"], p["io_time"]) == expected[pid], f"service for PID {pid}")
        require(service[pid] == p["cpu_time"], f"trace CPU service for PID {pid}")
        require(p["turnaround"] == p["cpu_time"] + p["io_time"] + p["waiting"], "turnaround")
        ratios.append(p["cpu_time"] / p["turnaround"])
    fairness = sum(ratios) ** 2 / (len(ratios) * sum(x * x for x in ratios))
    require(math.isclose(fairness, stats["jain_fairness"], rel_tol=1e-10), "Jain index")
    return new_quanta


def simulate(exe, workload, policy, stem):
    trace = stem.with_suffix(".trace.csv")
    result = stem.with_suffix(".json")
    console = stem.with_suffix(".console.txt")
    argv = [
        str(exe), str(workload), "--policy", policy, "--switch-cost", str(SWITCH_COST),
        "--quantum", str(RR_QUANTUM), "--priority-preemptive", "1",
        "--tick-limit", str(TICK_LIMIT), "--starvation-threshold", str(WAIT_THRESHOLD),
        "--trace", str(trace), "--json", str(result),
    ]
    with console.open("w", encoding="utf-8") as stream:
        subprocess.run(argv, stdout=stream, check=True, timeout=60)
    return trace, result


def run(exe, output, demo):
    output.mkdir(parents=True, exist_ok=True)
    rows, decisions, replays = [], [], []
    for key in ("W1",) if demo else ("W1", "W2", "W3", "W4"):
        workload = ROOT / "workloads" / f"{key}.csv"
        expected = read_service(workload)
        input_hash = digest(workload)
        run_dir = output / key
        run_dir.mkdir(exist_ok=True)
        for policy in POLICIES:
            trace, result = simulate(exe, workload, policy, run_dir / policy)
            data = json.loads(result.read_text(encoding="ascii"))
            cfg = data["config"]
            require((cfg["switch_cost"], cfg["tick_limit"], cfg["starvation_threshold"]) ==
                    (SWITCH_COST, TICK_LIMIT, WAIT_THRESHOLD), "settings match")
            require(data["policy"].lower() == policy, "selected policy")
            logged = validate(trace, data, cfg, expected, policy)
            if key == "W3":
                repeat_trace, repeat_result = simulate(exe, workload, policy, run_dir / f"{policy}_repeat")
                require(trace.read_bytes() == repeat_trace.read_bytes(), f"{policy} W3 trace replay")
                require(result.read_bytes() == repeat_result.read_bytes(), f"{policy} W3 JSON replay")
                replays.append({"workload": key, "policy": policy, "seed": SEEDS[key],
                                "trace_sha256": digest(trace), "metrics_sha256": digest(result),
                                "match": True})
            for event in logged:
                phase = "interactive" if event["time"] < PHASE_CHANGE else "cpu-heavy"
                decisions.append({"workload": key, "seed": SEEDS[key],
                                  "phase": phase if key == "W4" else "", **event})
            s = data["summary"]
            rows.append({
                "workload": key, "policy": policy, "seed": SEEDS[key],
                "input_sha256": input_hash, "switch_cost_ticks": SWITCH_COST,
                "tick_limit": TICK_LIMIT, "excessive_wait_threshold": WAIT_THRESHOLD,
                "policy_settings": SETTINGS[policy], **s,
                **{k: v for k, v in data["policy_details"].items()
                   if k in ("dispatches", "preemptions", "boosts", "aging_promotions")},
            })
            print(f"{key:2} {policy:8} total={s['total_ticks']:5} "
                  f"wait={s['average_waiting']:8.2f} response={s['average_response']:8.2f} "
                  f"switches={s['context_switches']:4}", flush=True)
    write_csv(output / "summary.csv", rows)
    write_csv(output / "aadrr_decisions.csv", decisions)
    if not demo:
        write_csv(output / "stress_replay.csv", replays)
        phase_rows = []
        for phase in ("interactive", "cpu-heavy"):
            values = [x["quantum"] for x in decisions if x["workload"] == "W4" and x["phase"] == phase]
            require(bool(values), f"W4 has {phase} dispatches")
            phase_rows.append({"phase": phase, "change_tick": PHASE_CHANGE,
                               "dispatches": len(values), "min_quantum": min(values),
                               "max_quantum": max(values), "mean_quantum": sum(values) / len(values)})
        write_csv(output / "aadrr_w4_phases.csv", phase_rows)
    print(f"Validated {len(rows)} primary runs and {len(replays)} deterministic W3 replays.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("simulator", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "benchmark-results")
    parser.add_argument("--demo", action="store_true", help="run only W1")
    args = parser.parse_args()
    try:
        run(args.simulator.resolve(), args.output.resolve(), args.demo)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
