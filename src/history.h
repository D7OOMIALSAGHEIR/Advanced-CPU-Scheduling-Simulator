#ifndef HISTORY_H
#define HISTORY_H

#include <stdint.h>

/* Equal weight on completed CPU service and the previous estimate, with
   integer round-half-up. A run's tick limit bounds both operands. */
static inline int64_t burst_estimate(int64_t previous, int64_t completed)
{
    return (previous + completed + 1) / 2;
}

static inline int64_t clamp_ticks(int64_t value, int64_t minimum, int64_t maximum)
{
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

#endif
