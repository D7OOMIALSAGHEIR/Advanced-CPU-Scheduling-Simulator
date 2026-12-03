#include "simulation.h"

#include <inttypes.h>
#include <stdarg.h>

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

SimConfig sim_default_config(void)
{
    SimConfig config = {1, 1000000, 50};
    return config;
}

bool sim_validate_config(const SimConfig *config, char *error, size_t size)
{
    if (config == NULL || config->switch_cost < 0 ||
        config->switch_cost > SIM_MAX_TIME || config->tick_limit <= 0 ||
        config->tick_limit > SIM_MAX_TIME || config->starvation_threshold < 0 ||
        config->starvation_threshold > SIM_MAX_TIME) {
        return fail(error, size, "invalid config: tick limit must be positive; switch cost and threshold nonnegative; all <= %" PRId64,
                    SIM_MAX_TIME);
    }
    return true;
}

void sim_calculate_metrics(const Workload *workload, const SimConfig *config,
                              SimResult *result)
{
    double waiting = 0.0;
    double turnaround = 0.0;
    double response = 0.0;
    double sum_x = 0.0;
    double sum_x_squared = 0.0;
    for (size_t i = 0U; i < result->count; ++i) {
        ProcessResult *p = &result->processes[i];
        int64_t turn = p->completion - workload->processes[i].arrival;
        waiting += (double)p->waiting;
        turnaround += (double)turn;
        response += (double)(p->first_run - workload->processes[i].arrival);
        double x = (double)p->cpu_time / (double)turn;
        sum_x += x;
        sum_x_squared += x * x;
        if (p->max_ready_wait > result->max_ready_wait) {
            result->max_ready_wait = p->max_ready_wait;
        }
        if (p->max_ready_wait > config->starvation_threshold) {
            ++result->excessive_wait_processes;
        }
    }
    double n = (double)result->count;
    result->average_waiting = waiting / n;
    result->average_turnaround = turnaround / n;
    result->average_response = response / n;
    result->throughput_per_100_ticks = 100.0 * n / (double)result->total_ticks;
    result->useful_cpu_utilization = (double)result->run_ticks / (double)result->total_ticks;
    result->jain_fairness = (sum_x * sum_x) / (n * sum_x_squared);
}

bool simulation_verify(const Workload *workload, const SimResult *result,
                       char *error, size_t size)
{
    if (!workload_validate(workload, error, size)) {
        return false;
    }
    if (result == NULL || result->count != workload->count ||
        result->completed != workload->count || result->total_ticks <= 0 ||
        result->total_ticks > SIM_MAX_TIME || result->run_ticks < 0 ||
        result->idle_ticks < 0 || result->switch_ticks < 0 ||
        result->run_ticks > result->total_ticks || result->idle_ticks > result->total_ticks ||
        result->switch_ticks > result->total_ticks ||
        result->run_ticks + result->idle_ticks + result->switch_ticks != result->total_ticks) {
        return fail(error, size, "invariant failed: completion or total time conservation");
    }
    int64_t cpu_sum = 0;
    for (size_t i = 0U; i < result->count; ++i) {
        const ProcessSpec *spec = &workload->processes[i];
        const ProcessResult *p = &result->processes[i];
        int64_t expected_cpu = 0;
        int64_t expected_io = 0;
        for (size_t j = 0U; j < spec->burst_count; ++j) {
            if (j % 2U == 0U) {
                expected_cpu += spec->bursts[j];
            } else {
                expected_io += spec->bursts[j];
            }
        }
        if (p->state != DONE || p->cpu_time != expected_cpu || p->io_time != expected_io ||
            p->waiting < 0 || p->waiting > result->total_ticks || p->max_ready_wait < 0 ||
            p->max_ready_wait > p->waiting || p->first_run < spec->arrival ||
            p->first_run >= p->completion || p->completion > result->total_ticks ||
            p->completion - spec->arrival != p->cpu_time + p->io_time + p->waiting) {
            return fail(error, size, "invariant failed: PID %d service or turnaround conservation", spec->pid);
        }
        if (cpu_sum > result->run_ticks - p->cpu_time) {
            return fail(error, size, "invariant failed: process CPU total exceeds RUN ticks");
        }
        cpu_sum += p->cpu_time;
    }
    if (cpu_sum != result->run_ticks) {
        return fail(error, size, "invariant failed: CPU service differs from RUN ticks");
    }
    return true;
}

void simulation_print(FILE *output, const Workload *workload,
                      const SimConfig *config, const SimResult *result)
{
    if (result->policy_name != NULL) {
        (void)fprintf(output, "%s team simulator (1 tick = 1 ms)\n", result->policy_name);
        (void)fprintf(output, "Dispatches: %" PRId64 " | Preemptions: %" PRId64
                      " | Boosts: %zu | Aging promotions: %zu\n", result->dispatches,
                      result->preemptions, result->priority_boosts, result->aging_promotions);
    } else {
        (void)fprintf(output, "FCFS reference simulator (1 tick = 1 ms)\n");
    }
    (void)fprintf(output, "Switch cost: %" PRId64 " | Tick limit: %" PRId64 " | Excessive-wait threshold: %" PRId64 "\n",
                  config->switch_cost, config->tick_limit, config->starvation_threshold);
    (void)fprintf(output, "PID  Arrival Priority CPU   I/O   First  Finish Wait  Turn   Resp  MaxReady\n");
    for (size_t i = 0U; i < result->count; ++i) {
        const ProcessSpec *s = &workload->processes[i];
        const ProcessResult *p = &result->processes[i];
        (void)fprintf(output, "%-4d %-7" PRId64 " %-8d %-5" PRId64 " %-5" PRId64 " %-6" PRId64 " %-6" PRId64 " %-5" PRId64 " %-6" PRId64 " %-5" PRId64 " %" PRId64 "\n",
                      s->pid, s->arrival, s->priority, p->cpu_time, p->io_time,
                      p->first_run, p->completion, p->waiting, p->completion - s->arrival,
                      p->first_run - s->arrival, p->max_ready_wait);
    }
    (void)fprintf(output, "Completed: %zu/%zu | Total: %" PRId64 " | RUN: %" PRId64 " | IDLE: %" PRId64 " | SWITCH: %" PRId64 "\n",
                  result->completed, result->count, result->total_ticks, result->run_ticks,
                  result->idle_ticks, result->switch_ticks);
    (void)fprintf(output, "Average waiting: %.6f | Turnaround: %.6f | Response: %.6f\n",
                  result->average_waiting, result->average_turnaround, result->average_response);
    (void)fprintf(output, "Throughput/100 ticks: %.6f | Useful CPU utilization: %.6f%%\n",
                  result->throughput_per_100_ticks, 100.0 * result->useful_cpu_utilization);
    (void)fprintf(output, "Context switches: %" PRId64 " | Max continuous ready wait: %" PRId64 " | Excessive-wait processes: %zu\n",
                  result->context_switches, result->max_ready_wait, result->excessive_wait_processes);
    (void)fprintf(output, "Jain fairness (CPU service / turnaround): %.9f\nInvariants: PASS\n",
                  result->jain_fairness);
    (void)fprintf(output, "Excessive waiting is an indicator, not proof of indefinite starvation.\n");
}

bool simulation_write_json(FILE *output, const Workload *workload,
                           const SimConfig *config, const SimResult *result)
{
    if (output == NULL) {
        return false;
    }
    (void)fprintf(output, "{\n  \"policy\": \"%s\",\n  \"tick_ms\": 1,\n  \"config\": {\"switch_cost\": %" PRId64 ", \"tick_limit\": %" PRId64 ", \"starvation_threshold\": %" PRId64 "},\n",
                  result->policy_name == NULL ? "FCFS" : result->policy_name,
                  config->switch_cost, config->tick_limit, config->starvation_threshold);
    if (result->policy_name != NULL) {
        (void)fprintf(output, "  \"policy_details\": {\"rr_quantum\": %d, "
                      "\"priority_preemptive\": %s, \"priority_aging\": %" PRId64
                      ", \"dispatches\": %" PRId64
                      ", \"preemptions\": %" PRId64 ", \"boosts\": %zu, "
                      "\"aging_promotions\": %zu, \"aadrr_a\": %d, \"aadrr_b\": %d, "
                      "\"aadrr_cycles\": %" PRId64 "},\n", result->rr_quantum,
                      result->priority_preemptive ? "true" : "false", result->priority_aging,
                      result->dispatches,
                      result->preemptions, result->priority_boosts, result->aging_promotions,
                      result->aadrr_a, result->aadrr_b, result->aadrr_cycles);
    }
    (void)fprintf(output, "  \"processes\": [\n");
    for (size_t i = 0U; i < result->count; ++i) {
        const ProcessSpec *s = &workload->processes[i];
        const ProcessResult *p = &result->processes[i];
        (void)fprintf(output, "    {\"pid\": %d, \"arrival\": %" PRId64 ", \"priority\": %d, \"state\": \"DONE\", \"cpu_time\": %" PRId64 ", \"io_time\": %" PRId64 ", \"first_run\": %" PRId64 ", \"completion\": %" PRId64 ", \"waiting\": %" PRId64 ", \"turnaround\": %" PRId64 ", \"response\": %" PRId64 ", \"max_continuous_ready_wait\": %" PRId64 ", \"excessive_wait\": %s}%s\n",
                      s->pid, s->arrival, s->priority, p->cpu_time, p->io_time, p->first_run,
                      p->completion, p->waiting, p->completion - s->arrival, p->first_run - s->arrival,
                      p->max_ready_wait, p->max_ready_wait > config->starvation_threshold ? "true" : "false",
                      i + 1U == result->count ? "" : ",");
    }
    (void)fprintf(output, "  ],\n  \"summary\": {\n    \"completed\": %zu,\n    \"total_ticks\": %" PRId64 ",\n    \"run_ticks\": %" PRId64 ",\n    \"idle_ticks\": %" PRId64 ",\n    \"switch_ticks\": %" PRId64 ",\n    \"context_switches\": %" PRId64 ",\n",
                  result->completed, result->total_ticks, result->run_ticks,
                  result->idle_ticks, result->switch_ticks, result->context_switches);
    (void)fprintf(output, "    \"average_waiting\": %.12g,\n    \"average_turnaround\": %.12g,\n    \"average_response\": %.12g,\n    \"throughput_per_100_ticks\": %.12g,\n    \"useful_cpu_utilization\": %.12g,\n    \"max_continuous_ready_wait\": %" PRId64 ",\n    \"excessive_wait_processes\": %zu,\n    \"jain_fairness\": %.12g,\n    \"invariants_passed\": true\n  }\n}\n",
                  result->average_waiting, result->average_turnaround, result->average_response,
                  result->throughput_per_100_ticks, result->useful_cpu_utilization,
                  result->max_ready_wait, result->excessive_wait_processes, result->jain_fairness);
    return fflush(output) == 0 && ferror(output) == 0;
}
