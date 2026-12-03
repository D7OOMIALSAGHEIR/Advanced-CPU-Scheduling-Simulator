#include "scheduler.h"
#include "history.h"
#include "ready_queue.h"

#include <string.h>

enum { LEVELS = 4, BOTTOM = LEVELS - 1, AGE_TICKS = 50, BOOST_TICKS = 200 };
static const int64_t minimum[] = {2, 4, 8};
static const int64_t maximum[] = {4, 8, 16};

typedef struct {
    int level;
    int64_t estimate;
    int64_t assigned;
    int64_t left;
    int64_t level_since;
} Feedback;

static ReadyQueue queues[LEVELS];
static Feedback feedback[SIM_MAX_PROCESSES];
static Process *population;
static size_t population_count;

static void init(void)
{
    memset(queues, 0, sizeof(queues));
    memset(feedback, 0, sizeof(feedback));
}

static bool bind(Process *processes, size_t count)
{
    if (processes == NULL || count == 0 || count > SIM_MAX_PROCESSES) {
        return false;
    }
    population = processes;
    population_count = count;
    return true;
}

static void cleanup(void)
{
    init();
    population = NULL;
    population_count = 0;
}

static void fresh_slice(Feedback *f)
{
    if (f->level == BOTTOM) {
        f->assigned = 0; /* The bottom queue is FCFS. */
    } else {
        /* The largest estimate comes from bounded elapsed CPU service. */
        int64_t proposed = (3 * f->estimate + 1) / 2;
        f->assigned = clamp_ticks(proposed, minimum[f->level], maximum[f->level]);
    }
    f->left = f->assigned;
}

static void arrive(Process *p)
{
    feedback[p->index] = (Feedback){.estimate = 4, .level_since = p->ready_since};
    ready_append(&queues[0], p);
}

static void unblock(Process *p)
{
    Feedback *f = &feedback[p->index];
    f->level_since = p->ready_since;
    ready_append(&queues[f->level], p);
}

static Process *pick_next(void)
{
    for (int level = 0; level < LEVELS; ++level) {
        Process *p = ready_remove(&queues[level], NULL);
        if (p != NULL) {
            Feedback *f = &feedback[p->index];
            if (f->left == 0) {
                fresh_slice(f);
            }
            return p;
        }
    }
    return NULL;
}

static int should_preempt(Process *p)
{
    const Feedback *f = &feedback[p->index];
    if (f->level != BOTTOM && f->left == 0) {
        return 1;
    }
    for (int level = 0; level < f->level; ++level) {
        if (queues[level].head != NULL) {
            return 1;
        }
    }
    return 0;
}

static void requeue_preempted(Process *p)
{
    Feedback *f = &feedback[p->index];
    f->level_since = p->ready_since;
    if (f->level != BOTTOM && f->left == 0) {
        ++f->level;
        f->assigned = 0;
        ready_append(&queues[f->level], p);
    } else {
        /* An interruption by a higher queue preserves position and budget. */
        ready_prepend(&queues[f->level], p);
    }
}

static void run_tick(Process *p)
{
    Feedback *f = &feedback[p->index];
    if (f->left > 0) {
        --f->left;
    }
}

static void burst_end(Process *p, int64_t service, bool will_block)
{
    Feedback *f = &feedback[p->index];
    f->estimate = burst_estimate(f->estimate, service);
    if (will_block && f->level > 0 && f->estimate < 6 &&
        (f->level == BOTTOM || f->left > 0)) {
        --f->level;
    }
    f->assigned = 0;
    f->left = 0;
}

static BoundaryEvents boundary(int64_t now, Process *active)
{
    BoundaryEvents events = {0};
    if (now > 0 && now % BOOST_TICKS == 0) {
        ReadyQueue top = {0};
        /* Preserve FIFO order within each old queue and concatenate by rank. */
        for (int level = 0; level < LEVELS; ++level) {
            while (queues[level].head != NULL) {
                ready_append(&top, ready_remove(&queues[level], NULL));
            }
        }
        queues[0] = top;
        for (size_t i = 0; i < population_count; ++i) {
            if (population[i].state != NEW && population[i].state != DONE) {
                Feedback *f = &feedback[i];
                f->level = 0;
                f->assigned = 0;
                f->left = 0;
                f->level_since = now;
            }
        }
        if (active != NULL) {
            fresh_slice(&feedback[active->index]);
        }
        events.boost = 1;
        return events; /* Boost takes precedence over aging. */
    }
    /* Visit a destination before its source, so a process ages at most once
       per boundary. Aging does not reset the engine's continuous wait. */
    for (int level = 1; level < LEVELS; ++level) {
        Process *previous = NULL;
        Process *p = queues[level].head;
        while (p != NULL) {
            Process *next = p->next;
            Feedback *f = &feedback[p->index];
            int64_t since = p->ready_since > f->level_since ? p->ready_since : f->level_since;
            if (now - since >= AGE_TICKS) {
                (void)ready_remove(&queues[level], previous);
                --f->level;
                f->assigned = 0;
                f->left = 0;
                f->level_since = now;
                ready_append(&queues[level - 1], p);
                ++events.aged;
            } else {
                previous = p;
            }
            p = next;
        }
    }
    return events;
}

static DispatchInfo dispatch_info(const Process *p)
{
    const Feedback *f = &feedback[p->index];
    size_t ready_count = 1;
    for (int level = 0; level < LEVELS; ++level) {
        ready_count += queues[level].count;
    }
    return (DispatchInfo){f->level, f->left, f->estimate, ready_count};
}

Scheduler mlfq_scheduler = {
    .name = "MLFQ", .init = init, .on_arrival = arrive, .on_unblock = unblock,
    .pick_next = pick_next, .should_preempt = should_preempt, .boundary = boundary,
    .run_tick = run_tick, .burst_end = burst_end, .requeue_preempted = requeue_preempted,
    .dispatch_info = dispatch_info, .bind = bind, .cleanup = cleanup
};
