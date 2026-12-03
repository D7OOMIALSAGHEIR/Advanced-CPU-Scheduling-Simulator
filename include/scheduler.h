#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "process.h"

typedef struct {
    unsigned boost;
    size_t aged;
} BoundaryEvents;

typedef struct {
    int queue_level; /* -1 means no levels for this policy. */
    int64_t quantum; /* 0 means no quantum limit. */
    int64_t estimate;
    size_t ready_count; /* Includes the selected process when measured. */
} DispatchInfo;

typedef struct Scheduler {
    const char *name;
    void (*init)(void);
    void (*on_arrival)(Process *);
    void (*on_unblock)(Process *);
    Process *(*pick_next)(void);
    int (*should_preempt)(Process *);
    void (*on_exit)(Process *);
    /* Optional hooks. The engine calls boundary after arrivals/I/O, run_tick
       only for actual CPU service, and burst_end before a state transition. */
    BoundaryEvents (*boundary)(int64_t now, Process *active);
    void (*run_tick)(Process *);
    void (*burst_end)(Process *, int64_t service, bool will_block);
    void (*requeue_preempted)(Process *); /* Defaults to on_unblock. */
    DispatchInfo (*dispatch_info)(const Process *);
    bool (*bind)(Process *, size_t);
    const char *(*error)(void);
    void (*cleanup)(void);
} Scheduler;

extern Scheduler fcfs_scheduler;
extern Scheduler priority_scheduler;
extern Scheduler rr_scheduler;
extern Scheduler sjf_scheduler;
extern Scheduler srtf_scheduler;
extern Scheduler mlfq_scheduler;
extern Scheduler aadrr_scheduler;

int rr_set_quantum(int quantum);
int priority_set_preemptive(int enabled);
int priority_set_aging(int64_t interval); /* 0 = off; -1 if negative. */
int aadrr_set_weights(int a, int b);       /* rank weights; -1 if invalid. */
int64_t aadrr_cycles(void);               /* cycles started in the last run. */

#endif
