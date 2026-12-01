/*
 * animation.datatype counts time in frames of a fixed rate, GIF and WebP give
 * every picture its own duration. A picture is repeated over as many ticks as
 * it lasts.
 */
#ifndef A314PIC_TIMING_H
#define A314PIC_TIMING_H

#include <exec/types.h>

#define PIC_MAX_FPS	50
#define PIC_MAX_TICKS	32000UL

/*
 * The tick rate for n durations in milliseconds, such that there are at most
 * PIC_MAX_TICKS ticks. n is at most PIC_MAX_TICKS.
 */
UWORD pic_timing_rate(const UWORD *durations, ULONG n);

/*
 * The number of ticks at that rate. Every picture lasts at least one; the
 * total stays true to the sum of the durations. If map is not NULL it is
 * given the picture shown at every tick.
 */
ULONG pic_timing_map(const UWORD *durations, ULONG n, UWORD fps, UWORD *map);

#endif /* A314PIC_TIMING_H */
