#ifndef PROCESS_H
#define PROCESS_H

#include "simulation.h"

/* One live PCB layout for every policy in the integrated executable. Workload
   specs and result records are separate input/output values, not live PCBs. */
typedef struct Process {
    int pid;
    int priority;
    int64_t arrival;
    int64_t burst;
    int64_t remaining;
    int64_t burst_service;
    ProcessState state;
    size_t index;
    size_t burst_index;
    const ProcessSpec *spec;
    int64_t ready_since;
    int64_t io_ready_at;
    struct Process *next; /* Policy-owned intrusive ready list link. */
} Process;

#endif
