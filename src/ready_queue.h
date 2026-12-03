#ifndef READY_QUEUE_H
#define READY_QUEUE_H

#include "process.h"

typedef struct {
    Process *head;
    Process *tail;
    size_t count;
} ReadyQueue;

static inline void ready_append(ReadyQueue *q, Process *p)
{
    p->next = NULL;
    if (q->tail != NULL) {
        q->tail->next = p;
    } else {
        q->head = p;
    }
    q->tail = p;
    ++q->count;
}

static inline void ready_prepend(ReadyQueue *q, Process *p)
{
    p->next = q->head;
    q->head = p;
    if (q->tail == NULL) {
        q->tail = p;
    }
    ++q->count;
}

static inline Process *ready_remove(ReadyQueue *q, Process *previous)
{
    Process *p = previous == NULL ? q->head : previous->next;
    if (p == NULL) {
        return NULL;
    }
    if (previous == NULL) {
        q->head = p->next;
    } else {
        previous->next = p->next;
    }
    if (p == q->tail) {
        q->tail = previous;
    }
    p->next = NULL;
    --q->count;
    return p;
}

#endif
