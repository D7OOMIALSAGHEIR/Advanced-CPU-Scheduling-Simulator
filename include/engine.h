#ifndef ENGINE_H
#define ENGINE_H

#include "simulation.h"

typedef enum {
    POLICY_FCFS, POLICY_PRIORITY, POLICY_RR, POLICY_SJF, POLICY_SRTF,
    POLICY_MLFQ, POLICY_AADRR, POLICY_COUNT
} Policy;

typedef struct {
    Policy policy;
    int rr_quantum;
    bool priority_preemptive;
    int64_t priority_aging; /* 0 = off; only valid with POLICY_PRIORITY. */
    int aadrr_a;            /* AADRR rank weight on remaining CPU burst. */
    int aadrr_b;            /* AADRR rank weight on priority number. */
} EngineOptions;

EngineOptions engine_default_options(void);
bool engine_parse_policy(const char *name, Policy *policy);
bool engine_run(const Workload *workload, const SimConfig *config,
                const EngineOptions *options, FILE *trace, SimResult *result,
                char *error, size_t error_size);

#endif
