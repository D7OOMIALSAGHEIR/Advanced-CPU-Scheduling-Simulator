/* aadrr.c - Agent-Based Adaptive Dynamic Round Robin (AADRR)
 *
 * Follows Khan, Khan and Shah, "Agent-Based Adaptive Dynamic Round Robin
 * (AADRR) Scheduling Algorithm", IEEE Access 13 (2025) 18308-18324.
 *
 * The scheduler works in CYCLES. The "agent" is the code in start_cycle():
 * it observes the ready queue and makes every decision for the next cycle
 * on its own, with no user action.
 *
 *   1. Observe: take every READY process that is waiting for a new cycle.
 *   2. Rank:    rank = A * remaining CPU burst + B * priority number
 *               (smaller rank = served earlier; defaults A = 10, B = 5,
 *               the best pair in Table 7 of the paper).
 *   3. Sort:    ascending rank; ties by earlier arrival, then smaller PID.
 *   4. DTQ:     dynamic time quantum = median remaining CPU burst of the
 *               processes in this cycle (even count: round-half-up mean of
 *               the two middle values). Fixed for the whole cycle.
 *   5. Run:     each process in the cycle gets one turn of DTQ ticks.
 *   6. Finish:  if the remaining burst is <= DTQ + floor(sqrt(DTQ)), the
 *               process may finish in this turn instead of being cut a few
 *               ticks before the end (the paper's square-root rule).
 *   7. Repeat:  a preempted process, an arrival and an I/O return wait for
 *               the NEXT cycle, where ranks and DTQ are recalculated.
 *
 * Rules that make every run deterministic (same style as RR):
 *   - Arrivals and I/O returns never preempt; only quantum expiry does.
 *   - If the quantum expires and nobody else is ready, the process keeps the
 *     CPU with a renewed quantum (no switch, no preemption counted).
 *   - Burst completion at the exact expiry tick is a completion.
 *
 * Starvation: every process in a cycle runs once before any new cycle
 * starts, and a new cycle includes every waiting process, so a ready
 * process waits at most two cycles. Rank only orders work INSIDE a cycle.
 *
 * Input: the same CSV workload as every other policy. Like SJF and SRTF,
 * the rank reads the CPU burst length from the workload (oracle burst).
 */
#include "scheduler.h"
#include "ready_queue.h"

#include <stdlib.h>

static ReadyQueue pending;               /* waiting for the next cycle       */
static Process *cycle[SIM_MAX_PROCESSES]; /* sorted order of the current cycle */
static int64_t ranks[SIM_MAX_PROCESSES];  /* rank per process index           */
static size_t cycle_len;
static size_t cycle_pos;
static int64_t cycle_dtq;
static int64_t used;                     /* CPU ticks used in this turn      */
static DispatchInfo decision;
static int64_t weight_a = 10;
static int64_t weight_b = 5;
static int64_t cycles_started;

int aadrr_set_weights(int a, int b)
{
    if (a < 0 || b < 0 || (a == 0 && b == 0)) {
        return -1; /* keep the previous weights */
    }
    weight_a = a;
    weight_b = b;
    return 0;
}

int64_t aadrr_cycles(void)
{
    return cycles_started;
}

static void init(void)
{
    pending = (ReadyQueue){0};
    cycle_len = 0;
    cycle_pos = 0;
    cycle_dtq = 0;
    used = 0;
    cycles_started = 0;
    decision = (DispatchInfo){.queue_level = -1};
}

/* Arrivals, I/O returns and preempted processes all join the next cycle. */
static void join_next_cycle(Process *p)
{
    ready_append(&pending, p);
}

/* Integer square root, floor. */
static int64_t isqrt(int64_t n)
{
    int64_t r = 0;
    while ((r + 1) * (r + 1) <= n) {
        ++r;
    }
    return r;
}

/* Rank, then original arrival, then PID. */
static int compare(const void *x, const void *y)
{
    const Process *a = *(Process *const *)x;
    const Process *b = *(Process *const *)y;
    int64_t ra = ranks[a->index];
    int64_t rb = ranks[b->index];
    if (ra != rb) {
        return ra < rb ? -1 : 1;
    }
    if (a->arrival != b->arrival) {
        return a->arrival < b->arrival ? -1 : 1;
    }
    return (a->pid > b->pid) - (a->pid < b->pid);
}

static int compare_ticks(const void *x, const void *y)
{
    int64_t a = *(const int64_t *)x;
    int64_t b = *(const int64_t *)y;
    return (a > b) - (a < b);
}

/* The agent: observe, rank, sort, and choose the cycle's quantum. */
static void start_cycle(void)
{
    static int64_t bursts[SIM_MAX_PROCESSES];
    cycle_len = 0;
    cycle_pos = 0;
    Process *p;
    while ((p = ready_remove(&pending, NULL)) != NULL) {
        ranks[p->index] = weight_a * p->remaining + weight_b * p->priority;
        bursts[cycle_len] = p->remaining;
        cycle[cycle_len++] = p;
    }
    if (cycle_len == 0) {
        return;
    }
    qsort(cycle, cycle_len, sizeof(*cycle), compare);
    qsort(bursts, cycle_len, sizeof(*bursts), compare_ticks);
    size_t mid = cycle_len / 2;
    cycle_dtq = cycle_len % 2 != 0 ? bursts[mid] : (bursts[mid - 1] + bursts[mid] + 1) / 2;
    if (cycle_dtq < 1) {
        cycle_dtq = 1;
    }
    ++cycles_started;
}

static size_t ready_total(void)
{
    return (cycle_len - cycle_pos) + pending.count;
}

static Process *pick_next(void)
{
    if (cycle_pos == cycle_len) {
        start_cycle();
    }
    if (cycle_pos == cycle_len) {
        return NULL; /* nothing ready: the CPU idles */
    }
    size_t count = ready_total(); /* includes the selected process */
    Process *p = cycle[cycle_pos++];
    int64_t slice = p->remaining <= cycle_dtq + isqrt(cycle_dtq) ? p->remaining : cycle_dtq;
    decision = (DispatchInfo){-1, slice, cycle_dtq, count};
    used = 0;
    return p;
}

static void run_tick(Process *p)
{
    (void)p;
    ++used;
}

/* Preempt at the end of the slice only if someone else is waiting. */
static int should_preempt(Process *p)
{
    (void)p;
    return ready_total() != 0 && used > 0 && used % decision.quantum == 0;
}

static DispatchInfo dispatch_info(const Process *p)
{
    (void)p;
    return decision;
}

Scheduler aadrr_scheduler = {
    .name = "AADRR", .init = init, .on_arrival = join_next_cycle,
    .on_unblock = join_next_cycle, .pick_next = pick_next,
    .should_preempt = should_preempt, .run_tick = run_tick,
    .dispatch_info = dispatch_info, .cleanup = init
};
