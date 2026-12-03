#include "simulation.h"
#include "fcfs.h"

#include <inttypes.h>
#include <stdarg.h>
#include <string.h>

#define NO_PROCESS SIZE_MAX

static bool fail(char *error, size_t size, const char *format, ...)
{
    if (error != NULL && size > 0U) {
        va_list args;
        va_start(args, format);
        (void)vsnprintf(error, size, format, args);
        va_end(args);
    }
    return false;
}

static bool trace_tick(FILE *trace, int64_t time, const char *kind, int pid)
{
    if (trace == NULL) {
        return true;
    }
    if (pid == 0) {
        return fprintf(trace, "%" PRId64 ",%" PRId64 ",%s,\n", time, time + 1, kind) >= 0;
    }
    return fprintf(trace, "%" PRId64 ",%" PRId64 ",%s,%d\n", time, time + 1, kind, pid) >= 0;
}

/* This checks the engine's ownership rules, independently of the policy. */
static bool check_states(const SimResult *result, const FcfsQueue *queue,
                         size_t active, char *error, size_t size)
{
    size_t running = 0U;
    size_t ready = 0U;
    for (size_t i = 0U; i < result->count; ++i) {
        if (result->processes[i].state == RUNNING) {
            ++running;
            if (i != active) {
                return fail(error, size, "invariant failed: running process is not active");
            }
        } else if (result->processes[i].state == READY) {
            ++ready;
        }
    }
    size_t reserved = active != NO_PROCESS && result->processes[active].state == READY ? 1U : 0U;
    if (running > 1U || ready != queue->count + reserved) {
        return fail(error, size, "invariant failed: CPU or ready-queue ownership");
    }
    return true;
}

bool simulation_run(const Workload *workload, const SimConfig *config,
                    FILE *trace, SimResult *result, char *error, size_t size)
{
    if (result == NULL) {
        return fail(error, size, "missing simulation result destination");
    }
    if (!workload_validate(workload, error, size) ||
        !sim_validate_config(config, error, size)) {
        return false;
    }
    memset(result, 0, sizeof(*result));
    result->count = workload->count;
    FcfsQueue queue;
    if (!FCFS_POLICY.init(&queue, workload->count)) {
        return fail(error, size, "cannot initialize FCFS queue");
    }
    for (size_t i = 0U; i < result->count; ++i) {
        result->processes[i].state = NEW;
        result->processes[i].remaining = workload->processes[i].bursts[0];
        result->processes[i].first_run = -1;
    }
    bool ok = false;
    size_t active = NO_PROCESS;
    int last_pid = 0;
    int64_t switch_remaining = 0;
    int64_t time = 0;
    if (trace != NULL && fprintf(trace, "start,end,kind,pid\n") < 0) {
        (void)fail(error, size, "cannot write trace header");
        goto cleanup;
    }
    for (;;) {
        /* Boundary 1: commit the CPU work performed in [time-1,time). */
        if (active != NO_PROCESS) {
            ProcessResult *p = &result->processes[active];
            const ProcessSpec *spec = &workload->processes[active];
            if (p->state == RUNNING && p->remaining == 0) {
                if (p->burst_index + 1U == spec->burst_count) {
                    p->state = DONE;
                    p->completion = time;
                    ++result->completed;
                } else {
                    int64_t io = spec->bursts[p->burst_index + 1U];
                    p->state = BLOCKED;
                    p->io_ready_at = time + io;
                    p->io_time += io;
                    p->burst_index += 2U;
                    p->remaining = spec->bursts[p->burst_index];
                }
                active = NO_PROCESS;
            }
        }
        /* Boundary 2: new arrivals, preserving the original CSV row order. */
        for (size_t i = 0U; i < result->count; ++i) {
            ProcessResult *p = &result->processes[i];
            if (p->state == NEW && workload->processes[i].arrival == time) {
                p->state = READY;
                p->ready_since = time;
                if (!FCFS_POLICY.on_arrival(&queue, i)) {
                    (void)fail(error, size, "FCFS arrival queue overflow");
                    goto cleanup;
                }
            }
        }
        /* Boundary 3: independent I/O completions, also in input order.
           A zero-length I/O begun above is eligible in this same pass. */
        for (size_t i = 0U; i < result->count; ++i) {
            ProcessResult *p = &result->processes[i];
            if (p->state == BLOCKED && p->io_ready_at == time) {
                p->state = READY;
                p->ready_since = time;
                if (!FCFS_POLICY.on_unblock(&queue, i)) {
                    (void)fail(error, size, "FCFS unblock queue overflow");
                    goto cleanup;
                }
            }
        }
        if (result->completed == result->count) {
            break;
        }
        if (time >= config->tick_limit) {
            (void)fail(error, size, "simulation tick limit reached at %" PRId64 " (%zu/%zu completed)",
                       time, result->completed, result->count);
            goto cleanup;
        }
        /* FCFS never preempts a running burst. Selection only occurs when idle.
           During switching, active is reserved and remains READY. */
        if (active == NO_PROCESS && queue.count > 0U) {
            if (!FCFS_POLICY.pick_next(&queue, &active) || active >= result->count) {
                (void)fail(error, size, "invalid FCFS selection");
                goto cleanup;
            }
            int pid = workload->processes[active].pid;
            if (last_pid != 0 && pid != last_pid) {
                ++result->context_switches;
                switch_remaining = config->switch_cost;
            }
            last_pid = pid; /* Retained across both blocking and idle periods. */
        }
        const char *kind;
        int trace_pid = 0;
        if (active == NO_PROCESS) {
            kind = "IDLE";
            ++result->idle_ticks;
        } else if (switch_remaining > 0) {
            kind = "SWITCH";
            trace_pid = workload->processes[active].pid;
            --switch_remaining;
            ++result->switch_ticks;
        } else {
            ProcessResult *p = &result->processes[active];
            if (p->state == READY) {
                int64_t wait = time - p->ready_since;
                if (wait > p->max_ready_wait) {
                    p->max_ready_wait = wait;
                }
                p->state = RUNNING;
                if (p->first_run < 0) {
                    p->first_run = time;
                }
            }
            kind = "RUN";
            trace_pid = workload->processes[active].pid;
            --p->remaining;
            ++p->cpu_time;
            ++result->run_ticks;
        }
        if (!check_states(result, &queue, active, error, size)) {
            goto cleanup;
        }
        for (size_t i = 0U; i < result->count; ++i) {
            if (result->processes[i].state == READY) {
                ++result->processes[i].waiting;
            }
        }
        if (!trace_tick(trace, time, kind, trace_pid)) {
            (void)fail(error, size, "cannot write per-tick trace");
            goto cleanup;
        }
        ++time;
        result->total_ticks = time;
    }
    if (trace != NULL && fflush(trace) != 0) {
        (void)fail(error, size, "cannot flush trace");
        goto cleanup;
    }
    sim_calculate_metrics(workload, config, result);
    ok = simulation_verify(workload, result, error, size);
cleanup:
    FCFS_POLICY.cleanup(&queue);
    return ok;
}
