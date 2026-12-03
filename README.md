# Advanced CPU Scheduling Simulator

This ICS 433 project (Operating Systems) simulates one CPU in 1 ms time quantum. One C11 executable runs
FCFS, Fixed Priority, Round Robin (RR), SJF, SRTF, MLFQ and Agent-Based
Adaptive Dynamic Round Robin (AADRR) against the same CPU/I/O workload.
The policy modules from Phase 2 remain individually testable.

## Build, run and test

Install a C11 compiler (GCC or Clang), GNU Make and Python 3.10 or newer.
Python is used only for test/benchmark tooling and workload generation.
Run the commands from the directory containing this README.

Linux/macOS with GNU Make:

    make CC=clang all
    ./build/simulator workloads/W1.csv --policy mlfq --switch-cost 1 --trace trace.csv --json results.json
    make CC=clang test
    make CC=clang sanitize
    make CC=clang benchmark
    make CC=clang demo

Windows PowerShell with LLVM-MinGW Clang and mingw32-make on PATH:

    mingw32-make CC=clang all
    .\build\simulator.exe workloads/W1.csv --policy mlfq --switch-cost 1 --trace trace.csv --json results.json
    mingw32-make CC=clang test
    $env:ASAN_OPTIONS = 'detect_leaks=0:halt_on_error=1'
    $env:UBSAN_OPTIONS = 'halt_on_error=1:print_stacktrace=1'
    mingw32-make CC=clang sanitize
    mingw32-make CC=clang benchmark
    mingw32-make CC=clang demo

The regular build uses strict C11 warnings with warnings treated as errors.
Sanitizer support depends on the compiler/runtime. Recorded Windows sanitizer
runs used AddressSanitizer and UndefinedBehaviorSanitizer with leak detection
disabled. Set PYTHON=python3 when the interpreter uses that executable name.

Test targets:

- test-legacy reruns the existing FCFS simulator and provisional adapter
  suites, Priority, RR, and SJF/SRTF. It builds in build/legacy and writes its
  generated workloads/evidence there, so the Phase 2 evidence remains intact.
- test-adaptive runs the MLFQ and AADRR policy harness without the engine.
- test-integration exercises the actual combined CLI and asserts exact traces,
  hand-calculated metrics, error handling, and time conservation.
- sanitize runs the adaptive harness and the integrated CLI tests under
  ASan/UBSan. Regular Phase 2 test runs are separate.
- benchmark writes all 28 combinations and seven W3 replays.
- demo runs W1 through all seven policies and saves outputs to build/demo.

### Input and options

Each CSV row describes one process, with no header:

    pid,arrival,priority,cpu[,io,cpu...]
    1,0,5,2,3,4

A process must end with a CPU burst. PIDs must be positive and unique.
Arrival, priority and I/O durations may be zero. CPU bursts must be positive.
The loader preserves input order and accepts blank lines and comments whose first
non-whitespace character is #. Bounds are 1,024 processes, 31 bursts per
process, and 4,096 bytes per line. Malformed input and simulation tick-limit
failures return an error without publishing a partial successful run.

| Option | Default | Meaning |
| --- | --- | --- |
| --policy | fcfs | fcfs, priority, rr, sjf, srtf, mlfq or aadrr |
| --switch-cost | 1 | Ticks charged when switching between different PIDs |
| --quantum | 4 | Positive fixed quantum for RR |
| --priority-preemptive | 1 | Priority mode. 0 selects non-preemptive |
| --aadrr-a | 10 | AADRR rank weight on remaining CPU burst |
| --aadrr-b | 5 | AADRR rank weight on priority number |
| --priority-aging | 0 | Priority aging interval in ticks. 0 is off; values above 0 need --policy priority |
| --tick-limit | 1000000 | Max elapsed ticks. Completion exactly at the limit succeeds |
| --starvation-threshold | 50 | Strict threshold for excessive continuous READY wait |
| --trace | trace.csv | Per-tick CSV |
| --json | results.json | Per-process and summary metrics |

## Shared engine and policy interface

The root Makefile compiles all seven policies against include/process.h and
include/scheduler.h. Process is the live PCB, ProcessSpec describes immutable
workload input, and ProcessResult stores metrics. The provisional headers under
the Phase 2 folders are only used to rerun their original exercises. The root
build reuses the FCFS circular-index queue and adapter, workload parser, CLI
file handling and metric calculations. It compiles src/engine.c as its engine.
The standalone FCFS reference build separately compiles its earlier engine for
the preserved Phase 2 tests.

The engine owns elapsed time, state transitions, I/O and switching. Policies
own ready queues and policy state. In addition to the original callbacks, an
adaptive policy can observe time boundaries, actual RUN ticks and completed
CPU service. It can handle preemption requeue separately from I/O unblocking.
Binding and cleanup hooks support the FCFS adapter and MLFQ. One simulation
runs at a time because the existing policy callbacks hold per-run state in
file-scope variables.

### Boundary and switch rules

Each boundary t uses this order:

1. Commit a CPU burst that completed in the preceding tick. Mark DONE or
   schedule I/O at t plus its duration. Completion wins over quantum expiry.
2. Admit arrivals in input order, then completed I/O in input order. A
   zero-length I/O can return here. New FIFO entries follow existing entries.
3. Apply MLFQ boost if due, otherwise apply aging.
4. Evaluate preemption/expiry on a running process, requeue it as the policy
   requires, dispatch if needed, and execute one RUN, IDLE or SWITCH tick.

First dispatch is free. Each later dispatch to a different PID counts once,
even across an idle period or at zero switch cost. A dispatch to the same PID
is free. The selected process remains READY while reserved for switch ticks
and receives its first CPU tick before it can be preempted. Arrivals, I/O,
aging and boosts continue during switching. The reservation does not spend
any of the quantum, and its delay counts toward waiting and response. An
arrival at RR expiry enters before the expired process. If nobody is waiting,
fixed RR renews its slice without a context switch.

FCFS order is entry order. SJF/SRTF rank the true next/remaining burst, then
original arrival, then PID. SJF does not preempt, and SRTF preempts only for a
strictly shorter remaining time. Fixed Priority ranks by smaller priority
number, then original arrival, then PID. In preemptive mode only a strictly
higher priority preempts. These baselines preserve their Phase 2 tie rules.

Optional Priority aging (--priority-aging A, A > 0) never changes the
workload priority. A process enters the ready list at its base priority.
Every A consecutive READY ticks since entry or its last promotion lower its
effective number by 1, down to 0, at boundary step 3. Only processes in the
ready list age, so a switch-reserved or running process does not. A dispatched
process keeps the effective priority it was picked with and returns to its
base only when it re-enters the ready list (arrival, I/O return or requeue
after preemption). Ranking uses the effective priority with the same tie rule.
A waiting process preempts only when its effective priority is strictly
smaller than the running process's effective priority. Promotions are reported as aging_promotions and in the trace's aged
column, and results.json records priority_aging. With A = 0 the schedule is
unchanged.

### Adaptive policy decisions for team review

MLFQ uses the Phase 2 design's four ordered queues, upper caps of 4, 8 and
16 ticks, bottom FCFS, 50-tick aging and 200-tick boosts. The following details
complete the design where the attachments did not specify an exact rule:

- Begin in Q0 with estimate 4. After a completed CPU burst update the estimate
  with round-half-up of (previous estimate + actual service) / 2. CPU-only
  slicing and preemptions do not update the estimate.
- Upper quanta are round-half-up of 1.5 times the estimate, clamped to
  [2,4], [4,8] and [8,16]. Q3 has no quantum. Exhausting an upper slice
  demotes to the next queue's tail, even when the same process is redispatched.
- On blocking, promote by one level when the updated estimate is below 6 and
  the process yielded before expiry (or ran in Q3). Other I/O returns keep
  the level. Unblock at the tail with a fresh slice. A burst finishing exactly
  at expiry follows the completion/I/O path and is not demoted.
- A higher queue interrupts any lower queue, including Q3. Requeue the
  interrupted process at the front of its level with its remaining budget.
  If the slice also expired, apply the expiry/demotion rule first.
- Age a queued process after 50 ticks at its current level, one level per
  boundary. Append at the higher queue's tail and reset that level's aging
  timer. The engine's continuous READY time still includes the full wait.
- At t=200,400,... a boost wins over aging and resets all live processes to Q0
  with fresh budgets. Merge ready queues by old rank and FIFO order within
  rank. Running or switch-reserved work stays selected. Blocked work returns
  to Q0 when its I/O completes. A boost keeps the completed-burst estimate.

AADRR follows Khan, Khan and Shah, "Agent-Based Adaptive Dynamic Round Robin
(AADRR) Scheduling Algorithm", IEEE Access 13 (2025). It works in cycles. At
the start of each cycle the agent (src/aadrr.c, start_cycle) observes every
waiting READY process and decides on its own:

- Rank = A x remaining CPU burst + B x priority number (defaults A = 10,
  B = 5, the paper's best pair). Smaller rank runs first; ties by earlier
  arrival, then smaller PID.
- Dynamic time quantum (DTQ) = median remaining CPU burst of the cycle
  (even count: round-half-up mean of the two middle values).
- Each process in the cycle gets one turn of DTQ ticks. If its remaining burst
  is at most DTQ + floor(sqrt(DTQ)), it may finish in that turn (the paper's
  square-root rule, read so that a nearly finished job is not cut short).
- Preempted processes, arrivals and I/O returns wait for the next cycle,
  where ranks and the DTQ are recalculated. So a ready process waits at most
  two cycles, which prevents starvation.
- Arrivals and I/O never preempt. If nobody else is ready at expiry, the
  process keeps the CPU with a renewed slice.

The trace records each dispatch: estimate = cycle DTQ, quantum = slice given,
ready_count = ready processes including the selected one. results.json
reports aadrr_a, aadrr_b and aadrr_cycles. Like SJF/SRTF, the rank reads the
CPU burst from the workload (oracle burst). The paper's worked example
(bursts 8/4/6, priorities 2/1/3) gives the same order P2, P3, P1 and DTQ 6.

### Outputs and metrics

A trace has one row per tick, with start, end, kind and pid. kind is RUN, IDLE
or SWITCH. A SWITCH row names the reserved target, and IDLE has an empty PID.
The dispatch column marks the selection boundary. queue_level uses -1 when
unused, quantum is the initial or carried budget on that dispatch (0 denotes
unbounded or unused), and estimate and ready_count record adaptive inputs.
boost and aged describe MLFQ events at the boundary. Filter dispatch=1 to
compare quantum decisions. The first four columns can directly produce Gantt
charts by combining adjacent rows of the same kind and PID.

| Metric | Definition |
| --- | --- |
| Waiting | Total READY time, including reserved switch time |
| Turnaround | Completion boundary minus arrival |
| Response | First actual RUN tick minus arrival |
| Useful CPU utilization | RUN ticks divided by total elapsed ticks, recorded as a fraction |
| Throughput | Completed processes per 100 elapsed ticks |
| Context switches | Changed PID dispatches after the first dispatch |
| Jain fairness | Jain's index of CPU service divided by turnaround for each process |
| Excessive wait | Number of processes with a continuous READY wait strictly above the threshold |

Elapsed time starts at zero and includes initial idle time. Preemptions are
policy decisions to stop a burst, so their count is distinct from changed-PID
switches. Excessive wait measures finite delay. It does not establish
indefinite starvation. Tests and benchmark validation check that RUN + IDLE +
SWITCH equals elapsed time, that all processes finish, and that process
turnaround equals CPU service + I/O time + READY wait.

## Reproducing the experiments

The checked-in CSV inputs are shared by every policy.

| Input | Seed | Scenario |
| --- | ---: | --- |
| W1 | 43301 | 10 mixed interactive and CPU-heavy processes |
| W2 | 43302 | 14 processes. Long low-priority jobs and staggered short jobs |
| W3 | 433 | The Phase 2 fixed-seed 256-process stress workload |
| W4 | 43304 | 8 interactive processes, then 12 CPU-heavy arrivals from tick 160 |

Run python tools/workloads.py to reproduce the input files. W1, W2 and W4
use a fixed 32-bit LCG. W3 copies the Phase 2 fixture byte for byte.

Run make benchmark to generate benchmark-results/ with per-run console output,
traces, and JSON. All policies use switch cost 1, tick limit 1,000,000 and wait
threshold 50. RR uses quantum 4 and Priority uses preemptive mode. The driver
verifies results against the trace and input service times, repeats W3 for all
seven policies, and requires byte-identical traces and metrics. summary.csv
contains the metrics and settings for all 28 runs. stress_replay.csv records the
matched hashes. aadrr_decisions.csv contains each agent decision, and
aadrr_w4_phases.csv summarizes quantum choices on either side of tick 160.

## Web interface (FastAPI)

The browser interface runs the same C simulator through a small FastAPI
backend (web/backend/app.py). The backend writes the workload to a temp
folder, calls build/simulator, and returns results.json plus merged Gantt
segments. The page (web/frontend/index.html, Chart.js bundled locally) shows
the metric tiles, an interactive Gantt chart, the quantum chosen at each
dispatch (AADRR/MLFQ/RR), per-process metrics, and a 7-policy comparison.

    make all
    pip install -r web/backend/requirements.txt
    uvicorn web.backend.app:app --reload
    # open http://127.0.0.1:8000

| Endpoint | Purpose |
| --- | --- |
| GET /api/workloads, /api/workloads/{name} | List and read workloads/*.csv |
| GET /api/policies | Policy keys and names |
| POST /api/simulate | Run one policy (workload name or custom csv + options) |
| POST /api/compare | Run several policies on the same workload |
| POST /api/gantt.png | Gantt chart drawn in Python with matplotlib |
| GET /api/benchmark | benchmark-results/summary.csv as JSON |

Set SIM_PATH if the simulator binary is somewhere else.
