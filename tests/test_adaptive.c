#include "scheduler.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static Process processes[4];

static void reset(Scheduler *policy)
{
    memset(processes, 0, sizeof(processes));
    for (size_t i = 0; i < sizeof(processes) / sizeof(*processes); ++i) {
        processes[i].index = i;
        processes[i].pid = (int)i + 1;
        processes[i].remaining = INT64_C(10000000000) + (int64_t)i;
    }
    if (policy->bind != NULL) {
        assert(policy->bind(processes, sizeof(processes) / sizeof(*processes)));
    }
    policy->init();
}

static Process *arrive(Scheduler *policy, size_t index, int64_t now)
{
    Process *p = &processes[index];
    p->state = READY;
    p->ready_since = now;
    policy->on_arrival(p);
    return p;
}

static Process *select_process(Scheduler *policy, Process *expected, int level, int64_t quantum)
{
    Process *p = policy->pick_next();
    assert(p == expected);
    DispatchInfo info = policy->dispatch_info(p);
    assert(info.queue_level == level && info.quantum == quantum);
    p->state = RUNNING;
    return p;
}

static void run_ticks(Scheduler *policy, Process *p, int64_t ticks)
{
    for (int64_t i = 0; i < ticks; ++i) {
        policy->run_tick(p);
    }
}

static void pause_process(Scheduler *policy, Process *p, int64_t now)
{
    assert(policy->should_preempt(p));
    p->state = READY;
    p->ready_since = now;
    policy->requeue_preempted(p);
}

static void mlfq_carry_and_io(void)
{
    Scheduler *s = &mlfq_scheduler;
    reset(s);
    Process *a = arrive(s, 0, 0);
    select_process(s, a, 0, 4);
    run_ticks(s, a, 4);
    pause_process(s, a, 4);
    select_process(s, a, 1, 6);
    run_ticks(s, a, 1);
    Process *b = arrive(s, 1, 5);
    pause_process(s, a, 5);
    select_process(s, b, 0, 4);
    b->state = DONE;
    select_process(s, a, 1, 5); /* Interrupted slice carries its remaining budget. */
    s->burst_end(a, 5, true);
    a->state = BLOCKED;
    a->ready_since = 7;
    s->on_unblock(a);
    select_process(s, a, 0, 4); /* EWMA becomes 5 and early I/O promotes one level. */
    assert(s->dispatch_info(a).estimate == 5);
    s->cleanup();
    puts("PASS MLFQ demotion, higher-queue preemption, carried budget and interactive I/O");
}

static void mlfq_bottom_fifo(void)
{
    Scheduler *s = &mlfq_scheduler;
    reset(s);
    Process *a = arrive(s, 0, 0);
    Process *b = arrive(s, 1, 0);
    const int64_t quanta[] = {4, 6, 8};
    int64_t now = 0;
    for (int level = 0; level < 3; ++level) {
        Process *pair[] = {a, b};
        for (size_t i = 0; i < 2; ++i) {
            Process *p = select_process(s, pair[i], level, quanta[level]);
            run_ticks(s, p, quanta[level]);
            now += quanta[level];
            pause_process(s, p, now);
        }
    }
    select_process(s, a, 3, 0);
    run_ticks(s, a, 10);
    assert(!s->should_preempt(a)); /* B in the same bottom queue cannot interrupt. */
    Process *c = arrive(s, 2, now + 10);
    pause_process(s, a, now + 10);
    select_process(s, c, 0, 4);
    c->state = DONE;
    select_process(s, a, 3, 0);
    a->state = DONE;
    select_process(s, b, 3, 0);
    assert(s->pick_next() == NULL);
    s->cleanup();
    puts("PASS MLFQ bottom FCFS and front-of-queue resume after higher-queue preemption");
}

static void mlfq_aging_and_boost(void)
{
    Scheduler *s = &mlfq_scheduler;
    reset(s);
    Process *a = arrive(s, 0, 0);
    select_process(s, a, 0, 4);
    run_ticks(s, a, 4);
    pause_process(s, a, 4);
    assert(s->boundary(53, NULL).aged == 0);
    assert(s->boundary(54, NULL).aged == 1);
    select_process(s, a, 0, 4);
    run_ticks(s, a, 4);
    pause_process(s, a, 146);

    Process *b = arrive(s, 1, 146);
    select_process(s, b, 0, 4);
    run_ticks(s, b, 4);
    pause_process(s, b, 150);
    select_process(s, a, 1, 6);
    a->state = BLOCKED;
    s->burst_end(a, 20, true); /* Long burst keeps it at Q1 while blocked. */
    Process *c = arrive(s, 2, 199);
    BoundaryEvents events = s->boundary(200, NULL);
    assert(events.boost == 1 && events.aged == 0);
    a->state = READY;
    a->ready_since = 200;
    s->on_unblock(a);
    select_process(s, c, 0, 4);
    select_process(s, b, 0, 4);
    select_process(s, a, 0, 4); /* Boost also updates blocked PCBs. */
    s->cleanup();
    puts("PASS MLFQ exact aging threshold, boost precedence and blocked-process boost");
}

static Process *arrive_with(Scheduler *policy, size_t index, int64_t remaining, int priority)
{
    processes[index].remaining = remaining;
    processes[index].priority = priority;
    processes[index].arrival = 0;
    return arrive(policy, index, 0);
}

/* Run a slice: the harness has no engine, so it lowers remaining itself. */
static void serve(Scheduler *policy, Process *p, int64_t ticks)
{
    run_ticks(policy, p, ticks);
    p->remaining -= ticks;
}

static void aadrr_paper_example_and_cycles(void)
{
    Scheduler *s = &aadrr_scheduler;

    /* Section III-A of the paper: A=10, B=5, all arrive at 0.
       Ranks 90, 45, 75 -> order P2, P3, P1; median burst 6 = DTQ. */
    assert(aadrr_set_weights(10, 5) == 0);
    reset(s);
    Process *p1 = arrive_with(s, 0, 8, 2);
    Process *p2 = arrive_with(s, 1, 4, 1);
    Process *p3 = arrive_with(s, 2, 6, 3);
    select_process(s, p2, -1, 4);
    assert(s->dispatch_info(p2).estimate == 6 && s->dispatch_info(p2).ready_count == 3);
    serve(s, p2, 4);
    select_process(s, p3, -1, 6);
    serve(s, p3, 6);
    select_process(s, p1, -1, 8); /* 8 <= 6 + sqrt(6): finish now. */
    assert(aadrr_cycles() == 1);

    /* Cycle rule: newcomers and preempted work wait for the next cycle. */
    reset(s);
    Process *a = arrive_with(s, 0, 10, 0);
    Process *b = arrive_with(s, 1, 3, 0);
    select_process(s, b, -1, 3);          /* DTQ = round-half-up (3+10)/2 = 7 */
    assert(s->dispatch_info(b).estimate == 7);
    serve(s, b, 3);
    Process *c = arrive_with(s, 2, 2, 0); /* arrives during cycle 1 */
    select_process(s, a, -1, 7);          /* 10 > 7 + 2: cut at 7 */
    serve(s, a, 6);
    assert(!s->should_preempt(a));
    serve(s, a, 1);
    assert(s->should_preempt(a));         /* C is waiting */
    a->state = READY;
    s->on_unblock(a);
    select_process(s, c, -1, 2);          /* cycle 2 re-ranks: C (20), A (30) */
    assert(s->dispatch_info(c).estimate == 3);
    serve(s, c, 2);
    select_process(s, a, -1, 3);
    assert(aadrr_cycles() == 2);

    /* Empty ready queue: the quantum is renewed, no preemption. */
    reset(s);
    a = arrive_with(s, 0, 50, 0);
    b = arrive_with(s, 1, 2, 0);
    select_process(s, b, -1, 2);
    serve(s, b, 2);
    select_process(s, a, -1, 26);         /* DTQ 26, 50 > 26 + 5 */
    serve(s, a, 26);
    assert(!s->should_preempt(a));
    serve(s, a, 26);
    assert(!s->should_preempt(a));

    /* Weights: pure priority order, and invalid pairs keep the old ones. */
    assert(aadrr_set_weights(0, 1) == 0);
    reset(s);
    a = arrive_with(s, 0, 2, 3);
    b = arrive_with(s, 1, 9, 0);
    select_process(s, b, -1, 6);          /* priority 0 first despite 9 > 2;
                                             DTQ = (2+9+1)/2 = 6, 9 > 6 + 2 */
    assert(aadrr_set_weights(0, 0) == -1 && aadrr_set_weights(-1, 5) == -1);
    assert(aadrr_set_weights(10, 5) == 0);
    s->cleanup();
    puts("PASS AADRR paper example, rank order, median DTQ, sqrt rule, cycles, renewal, weights");
}

int main(void)
{
    mlfq_carry_and_io();
    mlfq_bottom_fifo();
    mlfq_aging_and_boost();
    aadrr_paper_example_and_cycles();
    puts("4/4 adaptive policy test groups passed.");
    return 0;
}
