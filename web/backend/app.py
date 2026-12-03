"""FastAPI backend for the Advanced CPU Scheduling Simulator.

The scheduling itself is done by the C simulator (build/simulator). This
server only:
  1. writes the chosen workload to a temp folder,
  2. runs the C binary with the chosen policy and options,
  3. reads back results.json and trace.csv,
  4. returns JSON (metrics + merged Gantt segments) to the web interface.

Run from the repository root:
    make all
    pip install -r web/backend/requirements.txt
    uvicorn web.backend.app:app --reload
Then open http://127.0.0.1:8000
"""
from __future__ import annotations

import csv
import io
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Optional

from fastapi import FastAPI, HTTPException
from fastapi.responses import FileResponse, Response
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

ROOT = Path(__file__).resolve().parents[2]
WORKLOADS = ROOT / "workloads"
FRONTEND = ROOT / "web" / "frontend"
BENCHMARK = ROOT / "benchmark-results" / "summary.csv"
EXE = ".exe" if sys.platform.startswith("win") else ""
SIMULATOR = Path(os.environ.get("SIM_PATH", ROOT / "build" / f"simulator{EXE}"))

POLICIES = ["fcfs", "priority", "rr", "sjf", "srtf", "mlfq", "aadrr"]
POLICY_NAMES = {
    "fcfs": "First-Come, First-Served",
    "priority": "Priority",
    "rr": "Round Robin",
    "sjf": "Shortest Job First",
    "srtf": "Shortest Remaining Time First",
    "mlfq": "Multi-Level Feedback Queue",
    "aadrr": "Agent-Based Adaptive Dynamic RR",
}
MAX_CSV_BYTES = 200_000
TIMEOUT_SECONDS = 30

app = FastAPI(title="CPU Scheduling Simulator API", version="1.0")


class SimOptions(BaseModel):
    """Same options as the C command line."""
    workload: Optional[str] = Field(None, description="Name of a file in workloads/, e.g. W1")
    csv: Optional[str] = Field(None, description="Custom workload: pid,arrival,priority,cpu[,io,cpu...]")
    switch_cost: int = Field(1, ge=0, le=1000)
    quantum: int = Field(4, ge=1, le=10_000)
    priority_preemptive: bool = True
    priority_aging: int = Field(0, ge=0, le=1_000_000)
    aadrr_a: int = Field(10, ge=0, le=1_000_000)
    aadrr_b: int = Field(5, ge=0, le=1_000_000)
    tick_limit: int = Field(1_000_000, ge=1, le=5_000_000)


class SimRequest(SimOptions):
    policy: str = "aadrr"


class CompareRequest(SimOptions):
    policies: list[str] = Field(default_factory=lambda: list(POLICIES))


def load_workload(opts: SimOptions) -> str:
    if opts.csv and opts.csv.strip():
        if len(opts.csv.encode()) > MAX_CSV_BYTES:
            raise HTTPException(413, "Workload is too large")
        return opts.csv
    name = (opts.workload or "W1").removesuffix(".csv")
    path = (WORKLOADS / f"{name}.csv").resolve()
    if path.parent != WORKLOADS.resolve() or not path.is_file():
        raise HTTPException(404, f"Unknown workload '{name}'")
    return path.read_text()


def merge_trace(rows: list[dict]) -> list[dict]:
    """Join adjacent ticks of the same kind and PID into Gantt segments."""
    segments: list[dict] = []
    for row in rows:
        kind, pid = row["kind"], row["pid"]
        start, end = int(row["start"]), int(row["end"])
        dispatch = row.get("dispatch") == "1"
        last = segments[-1] if segments else None
        if last and last["kind"] == kind and last["pid"] == pid and last["end"] == start and not dispatch:
            last["end"] = end
        else:
            segments.append({"start": start, "end": end, "kind": kind, "pid": pid,
                             "quantum": int(row.get("quantum") or 0) if dispatch else None})
    return segments


def run_simulator(policy: str, opts: SimOptions) -> dict:
    if policy not in POLICIES:
        raise HTTPException(400, f"Unknown policy '{policy}'")
    if not SIMULATOR.is_file():
        raise HTTPException(500, f"Simulator not found at {SIMULATOR}. Run 'make all' first.")
    workload = load_workload(opts)
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        (tmp_path / "workload.csv").write_text(workload)
        cmd = [str(SIMULATOR), "workload.csv", "--policy", policy,
               "--switch-cost", str(opts.switch_cost), "--tick-limit", str(opts.tick_limit),
               "--trace", "trace.csv", "--json", "results.json"]
        if policy == "rr":
            cmd += ["--quantum", str(opts.quantum)]
        if policy == "priority":
            cmd += ["--priority-preemptive", "1" if opts.priority_preemptive else "0",
                    "--priority-aging", str(opts.priority_aging)]
        if policy == "aadrr":
            cmd += ["--aadrr-a", str(opts.aadrr_a), "--aadrr-b", str(opts.aadrr_b)]
        try:
            proc = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True,
                                  timeout=TIMEOUT_SECONDS, check=False)
        except subprocess.TimeoutExpired:
            raise HTTPException(504, "Simulation took too long")
        if proc.returncode != 0:
            raise HTTPException(400, (proc.stderr or proc.stdout).strip() or "Simulation failed")
        result = json.loads((tmp_path / "results.json").read_text())
        with open(tmp_path / "trace.csv", newline="") as f:
            rows = list(csv.DictReader(f))
    decisions = [{"time": int(r["start"]), "pid": r["pid"], "quantum": int(r["quantum"]),
                  "estimate": int(r["estimate"]), "ready_count": int(r["ready_count"])}
                 for r in rows if r.get("dispatch") == "1"]
    result["policy_key"] = policy
    result["policy_name"] = POLICY_NAMES[policy]
    result["gantt"] = merge_trace(rows)
    result["decisions"] = decisions
    result["console"] = proc.stdout
    return result


@app.get("/api/health")
def health():
    return {"ok": True, "simulator": str(SIMULATOR), "simulator_found": SIMULATOR.is_file()}


@app.get("/api/policies")
def policies():
    return [{"key": k, "name": POLICY_NAMES[k]} for k in POLICIES]


@app.get("/api/workloads")
def workloads():
    out = []
    for path in sorted(WORKLOADS.glob("*.csv")):
        lines = [l for l in path.read_text().splitlines() if l.strip() and not l.lstrip().startswith("#")]
        out.append({"name": path.stem, "processes": len(lines)})
    return out


@app.get("/api/workloads/{name}")
def workload(name: str):
    return {"name": name, "csv": load_workload(SimOptions(workload=name))}


@app.post("/api/simulate")
def simulate(req: SimRequest):
    return run_simulator(req.policy, req)


@app.post("/api/compare")
def compare(req: CompareRequest):
    results = []
    for policy in req.policies:
        r = run_simulator(policy, req)
        results.append({"policy": policy, "name": r["policy_name"], "summary": r["summary"],
                        "policy_details": r.get("policy_details", {})})
    return results


@app.get("/api/benchmark")
def benchmark():
    if not BENCHMARK.is_file():
        raise HTTPException(404, "Run 'make benchmark' first")
    with open(BENCHMARK, newline="") as f:
        return list(csv.DictReader(f))


@app.post("/api/gantt.png")
def gantt_png(req: SimRequest):
    """Gantt chart drawn in Python with matplotlib (for the report)."""
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        raise HTTPException(501, "pip install matplotlib to enable PNG charts")
    result = run_simulator(req.policy, req)
    segs = result["gantt"]
    pids = sorted({s["pid"] for s in segs if s["kind"] == "RUN"}, key=int)
    lane = {pid: i for i, pid in enumerate(pids)}
    fig, ax = plt.subplots(figsize=(12, 0.45 * len(pids) + 1.6))
    cmap = plt.get_cmap("tab20")
    for s in segs:
        if s["kind"] == "RUN":
            ax.broken_barh([(s["start"], s["end"] - s["start"])], (lane[s["pid"]] - 0.4, 0.8),
                           color=cmap(lane[s["pid"]] % 20))
        elif s["kind"] == "SWITCH":
            ax.axvspan(s["start"], s["end"], color="#cccccc", alpha=0.35, lw=0)
    ax.set_yticks(range(len(pids)), [f"P{p}" for p in pids])
    ax.invert_yaxis()
    ax.set_xlabel("Simulated time (ms)")
    ax.set_title(f"{result['policy_name']} Gantt chart (grey = context switch)")
    ax.grid(axis="x", alpha=0.3)
    fig.tight_layout()
    buf = io.BytesIO()
    fig.savefig(buf, format="png", dpi=130)
    plt.close(fig)
    return Response(buf.getvalue(), media_type="image/png")


@app.get("/")
def index():
    return FileResponse(FRONTEND / "index.html")


app.mount("/static", StaticFiles(directory=FRONTEND), name="static")
