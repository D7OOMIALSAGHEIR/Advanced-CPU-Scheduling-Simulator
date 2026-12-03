#include "engine.h"
#include "scheduler.h"
#include "team_fcfs.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const char *const names[POLICY_COUNT] = {
    "fcfs", "priority", "rr", "sjf", "srtf", "mlfq", "aadrr"
};

static bool fail(char *error, size_t size, const char *format, ...)
{
    if (error != NULL && size != 0) {
        va_list args;
        va_start(args, format);
        (void)vsnprintf(error, size, format, args);
        va_end(args);
    }
    return false;
}

EngineOptions engine_default_options(void)
{
    return (EngineOptions){POLICY_FCFS, 4, true, 0, 10, 5};
}

bool engine_parse_policy(const char *name, Policy *policy)
{
    if (name == NULL || policy == NULL) {
        return false;
    }
    for (int i = 0; i < POLICY_COUNT; ++i) {
        if (strcmp(name, names[i]) == 0) {
            *policy = (Policy)i;
            return true;
        }
    }
    return false;
}

static Scheduler get_scheduler(const EngineOptions *options)
{
    const Scheduler *const schedulers[POLICY_COUNT] = {
        &fcfs_scheduler, &priority_scheduler, &rr_scheduler, &sjf_scheduler,
        &srtf_scheduler, &mlfq_scheduler, &aadrr_scheduler
    };
    Scheduler scheduler = *schedulers[options->policy];
    if (options->policy == POLICY_FCFS) {
        scheduler.bind = team_fcfs_bind;
        scheduler.error = team_fcfs_error;
        scheduler.cleanup = team_fcfs_cleanup;
    }
    return scheduler;
}

static void make_ready(Process *p, int64_t now)
{
    p->state = READY;
    p->ready_since = now;
}

static void load_cpu_burst(Process *p)
{
    p->burst = p->spec->bursts[p->burst_index];
    p->remaining = p->burst;
    p->burst_service = 0;
}

static void finish_cpu_burst(const Scheduler *policy, Process *p,
                             SimResult *result, int64_t now)
{
    const bool will_block = p->burst_index + 1 < p->spec->burst_count;
    ProcessResult *out = &result->processes[p->index];
    if (policy->burst_end != NULL) {
        policy->burst_end(p, p->burst_service, will_block);
    }
    if (policy->on_exit != NULL) {
        policy->on_exit(p);
    }
    if (will_block) {
        int64_t io = p->spec->bursts[p->burst_index + 1];
        p->state = BLOCKED;
        p->io_ready_at = now + io;
        out->io_time += io;
        p->burst_index += 2;
        load_cpu_burst(p);
    } else {
        p->state = DONE;
        out->state = DONE;
        out->completion = now;
        ++result->completed;
    }
}

static void start_execution(Process *p, ProcessResult *out, int64_t now)
{
    int64_t waited = now - p->ready_since;
    out->waiting += waited;
    if (waited > out->max_ready_wait) {
        out->max_ready_wait = waited;
    }
    if (out->first_run < 0) {
        out->first_run = now;
    }
    p->state = RUNNING;
}

static bool write_tick(FILE *trace, int64_t now, const char *kind,
                       const Process *active, bool dispatch, DispatchInfo info,
                       BoundaryEvents boundary)
{
    if (trace == NULL) {
        return true;
    }
    if (fprintf(trace, "%" PRId64 ",%" PRId64 ",%s,", now, now + 1, kind) < 0) {
        return false;
    }
    if (active != NULL && fprintf(trace, "%d", active->pid) < 0) {
        return false;
    }
    return fprintf(trace, ",%d,%d,%" PRId64 ",%" PRId64 ",%zu,%u,%zu\n",
                   dispatch ? 1 : 0, info.queue_level, info.quantum, info.estimate,
                   info.ready_count, boundary.boost, boundary.aged) >= 0;
}

static bool check_policy_error(const Scheduler *policy, char *error, size_t size)
{
    const char *message = policy->error != NULL ? policy->error() : NULL;
    return message == NULL || fail(error, size, "%s", message);
}

bool engine_run(const Workload *workload, const SimConfig *config,
                const EngineOptions *options, FILE *trace, SimResult *result,
                char *error, size_t size)
{
    if (options == NULL || (unsigned)options->policy >= (unsigned)POLICY_COUNT ||
        options->rr_quantum <= 0 || result == NULL) {
        return fail(error, size, "invalid simulation options");
    }
    if (options->priority_aging < 0 ||
        (options->priority_aging > 0 && options->policy != POLICY_PRIORITY)) {
        return fail(error, size, "priority aging must be >= 0 and needs the priority policy");
    }
    if (options->aadrr_a < 0 || options->aadrr_b < 0 ||
        (options->aadrr_a == 0 && options->aadrr_b == 0)) {
        return fail(error, size, "AADRR weights must be >= 0 and not both 0");
    }
    if (!workload_validate(workload, error, size) || !sim_validate_config(config, error, size)) {
        return false;
    }

    Process *processes = calloc(workload->count, sizeof(*processes));
    if (processes == NULL) {
        return fail(error, size, "cannot allocate process table");
    }
    memset(result, 0, sizeof(*result));
    result->count = workload->count;

    Scheduler policy = get_scheduler(options);
    result->policy_name = policy.name;
    result->rr_quantum = options->policy == POLICY_RR ? options->rr_quantum : 0;
    result->priority_preemptive = options->policy == POLICY_PRIORITY &&
                                  options->priority_preemptive;
    result->priority_aging = options->policy == POLICY_PRIORITY ? options->priority_aging : 0;
    for (size_t i = 0; i < workload->count; ++i) {
        Process *p = &processes[i];
        p->spec = &workload->processes[i];
        p->pid = p->spec->pid;
        p->priority = p->spec->priority;
        p->arrival = p->spec->arrival;
        p->state = NEW;
        p->index = i;
        load_cpu_burst(p);
        result->processes[i].first_run = -1;
    }

    bool ok = false;
    if (options->policy == POLICY_RR) {
        (void)rr_set_quantum(options->rr_quantum);
    } else if (options->policy == POLICY_PRIORITY) {
        (void)priority_set_preemptive(options->priority_preemptive);
        (void)priority_set_aging(options->priority_aging);
    } else if (options->policy == POLICY_AADRR) {
        (void)aadrr_set_weights(options->aadrr_a, options->aadrr_b);
        result->aadrr_a = options->aadrr_a;
        result->aadrr_b = options->aadrr_b;
    }
    if (policy.bind != NULL && !policy.bind(processes, workload->count)) {
        (void)fail(error, size, "cannot bind %s to the process table", policy.name);
        goto cleanup;
    }
    policy.init();
    if (!check_policy_error(&policy, error, size)) {
        goto cleanup;
    }
    if (trace != NULL &&
        fputs("start,end,kind,pid,dispatch,queue_level,quantum,estimate,ready_count,boost,aged\n",
              trace) == EOF) {
        (void)fail(error, size, "cannot write trace header");
        goto cleanup;
    }

    Process *active = NULL;
    int last_pid = 0;
    int64_t switch_left = 0;
    for (int64_t now = 0; ; ++now) {
        /* CPU completion wins over expiry. Zero I/O is eligible below. */
        if (active != NULL && active->state == RUNNING && active->remaining == 0) {
            finish_cpu_burst(&policy, active, result, now);
            active = NULL;
        }
        if (result->completed == result->count) {
            result->total_ticks = now;
            break;
        }
        if (now >= config->tick_limit) {
            (void)fail(error, size, "simulation tick limit reached at %" PRId64 " (%zu/%zu complete)",
                       now, result->completed, result->count);
            goto cleanup;
        }

        for (size_t i = 0; i < workload->count; ++i) {
            Process *p = &processes[i];
            if (p->state == NEW && p->arrival == now) {
                make_ready(p, now);
                policy.on_arrival(p);
            }
        }
        for (size_t i = 0; i < workload->count; ++i) {
            Process *p = &processes[i];
            if (p->state == BLOCKED && p->io_ready_at == now) {
                make_ready(p, now);
                policy.on_unblock(p);
            }
        }
        if (!check_policy_error(&policy, error, size)) {
            goto cleanup;
        }

        BoundaryEvents events = {0};
        if (policy.boundary != NULL) {
            events = policy.boundary(now, active);
        }
        result->priority_boosts += events.boost;
        result->aging_promotions += events.aged;

        /* A reserved READY process cannot be displaced during switching or
           before its first useful tick. Arrivals/I/O/aging still happen. */
        if (active != NULL && active->state == RUNNING && policy.should_preempt(active)) {
            make_ready(active, now);
            if (policy.requeue_preempted != NULL) {
                policy.requeue_preempted(active);
            } else {
                policy.on_unblock(active);
            }
            ++result->preemptions;
            active = NULL;
        }
        bool dispatch = false;
        DispatchInfo info = {.queue_level = -1};
        if (active == NULL) {
            active = policy.pick_next();
            if (!check_policy_error(&policy, error, size)) {
                goto cleanup;
            }
            if (active != NULL) {
                if (active->state != READY) {
                    (void)fail(error, size, "policy dispatched PID %d outside READY", active->pid);
                    goto cleanup;
                }
                dispatch = true;
                ++result->dispatches;
                if (policy.dispatch_info != NULL) {
                    info = policy.dispatch_info(active);
                } else if (options->policy == POLICY_RR) {
                    info.quantum = options->rr_quantum;
                }
                if (last_pid != 0 && active->pid != last_pid) {
                    ++result->context_switches;
                    switch_left = config->switch_cost;
                }
                last_pid = active->pid;
            }
        }

        const char *kind;
        if (active == NULL) {
            kind = "IDLE";
            ++result->idle_ticks;
        } else if (switch_left != 0) {
            kind = "SWITCH";
            --switch_left;
            ++result->switch_ticks;
        } else {
            ProcessResult *out = &result->processes[active->index];
            if (active->state == READY) {
                start_execution(active, out, now);
            }
            kind = "RUN";
            --active->remaining;
            ++active->burst_service;
            ++out->cpu_time;
            ++result->run_ticks;
            if (policy.run_tick != NULL) {
                policy.run_tick(active);
            }
        }
        if (!write_tick(trace, now, kind, active, dispatch, info, events)) {
            (void)fail(error, size, "cannot write trace row");
            goto cleanup;
        }
    }
    if (trace != NULL && fflush(trace) != 0) {
        (void)fail(error, size, "cannot flush trace");
        goto cleanup;
    }
    if (options->policy == POLICY_AADRR) {
        result->aadrr_cycles = aadrr_cycles();
    }
    sim_calculate_metrics(workload, config, result);
    ok = simulation_verify(workload, result, error, size);

cleanup:
    if (policy.cleanup != NULL) {
        policy.cleanup();
    } else {
        policy.init(); /* Drop borrowed PCB pointers before freeing the table. */
    }
    free(processes);
    return ok;
}
