#include "scheduler.h"
#include "history.h"
#include "ready_queue.h"

#include <string.h>

enum { INITIAL_ESTIMATE = 4, MIN_QUANTUM = 2, MAX_QUANTUM = 16, BUSY_READY_COUNT = 4 };

static ReadyQueue ready;
static int64_t estimates[SIM_MAX_PROCESSES];
static int64_t used;
static DispatchInfo decision;

static void init(void)
{
    ready = (ReadyQueue){0};
    decision = (DispatchInfo){0};
    used = 0;
    memset(estimates, 0, sizeof(estimates));
}

static void arrive(Process *p)
{
    estimates[p->index] = INITIAL_ESTIMATE;
    ready_append(&ready, p);
}

static void requeue(Process *p)
{
    ready_append(&ready, p);
}

static Process *pick_next(void)
{
    size_t count = ready.count;
    Process *p = ready_remove(&ready, NULL);
    if (p != NULL) {
        int64_t estimate = estimates[p->index];
        int64_t proposed = count >= BUSY_READY_COUNT ? (estimate + 1) / 2 : estimate;
        decision = (DispatchInfo){-1, clamp_ticks(proposed, MIN_QUANTUM, MAX_QUANTUM),
                                  estimate, count};
        used = 0;
    }
    return p;
}

static void run_tick(Process *p)
{
    (void)p;
    ++used;
}

static int should_preempt(Process *p)
{
    (void)p;
    /* If nobody else is ready, renew the same quantum without a dispatch. */
    return ready.count != 0 && used > 0 && used % decision.quantum == 0;
}

static void burst_end(Process *p, int64_t service, bool will_block)
{
    (void)will_block;
    estimates[p->index] = burst_estimate(estimates[p->index], service);
}

static DispatchInfo dispatch_info(const Process *p)
{
    (void)p;
    return decision;
}

Scheduler aadrr_scheduler = {
    .name = "AADRR", .init = init, .on_arrival = arrive, .on_unblock = requeue,
    .pick_next = pick_next, .should_preempt = should_preempt, .run_tick = run_tick,
    .burst_end = burst_end, .dispatch_info = dispatch_info, .cleanup = init
};
