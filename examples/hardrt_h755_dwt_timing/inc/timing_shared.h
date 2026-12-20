#ifndef HARDRT_DWT_TIMING_SHARED_H
#define HARDRT_DWT_TIMING_SHARED_H

#include <stdint.h>

#define HRT_TIMING_CASE_EVENT_TO_TASK          1u
#define HRT_TIMING_CASE_SEM_ISR_READY          2u
#define HRT_TIMING_CASE_READY_TO_TASK          3u
#define HRT_TIMING_CASE_SCHEDULER_DECISION     4u
#define HRT_TIMING_CASE_EVENT_ISR_TO_TASK      5u
#define HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK     6u
#define HRT_TIMING_CASE_EVENT_SCAN_NONE        7u
#define HRT_TIMING_CASE_EVENT_SCAN_ONE         8u
#define HRT_TIMING_CASE_EVENT_SCAN_ALL         9u
#define HRT_TIMING_CASE_NOTIFY_ISR_NO_WAKE    10u
#define HRT_TIMING_CASE_NOTIFY_ISR_WAKE       11u
#define HRT_TIMING_CASE_YIELD_SWITCH          12u
#define HRT_TIMING_CASE_READY_SELECTION       13u
#define HRT_TIMING_CASE_SEM_TASK_HANDOFF      14u
#define HRT_TIMING_CASE_MUTEX_PI_HANDOFF      15u
#define HRT_TIMING_CASE_IRQ_BASELINE           16u
#define HRT_TIMING_CASE_IRQ_HP_NESTED          17u

#ifndef HRT_TIMING_CASE_ID
#define HRT_TIMING_CASE_ID HRT_TIMING_CASE_EVENT_TO_TASK
#endif

#ifndef HRT_TIMING_EVENT_HZ
#define HRT_TIMING_EVENT_HZ 1000u
#endif

#ifndef HRT_TIMING_TARGET_SAMPLES
#define HRT_TIMING_TARGET_SAMPLES 10000u
#endif

#ifndef HRT_TIMING_SIGNAL_WAITERS
#define HRT_TIMING_SIGNAL_WAITERS 1u
#endif

typedef struct {
    volatile uint32_t min;
    volatile uint32_t max;
    volatile uint32_t avg;
    volatile uint32_t count;
    volatile uint64_t sum;
} hrt_timing_stats_t;

extern volatile hrt_timing_stats_t g_timing_stats;
extern volatile uint32_t g_timing_start_cycles;
extern volatile uint32_t g_timing_case_id;
extern volatile uint32_t g_timing_event_hz;
extern volatile uint32_t g_timing_target_samples;
extern volatile uint32_t g_timing_signal_waiters;
extern volatile uint32_t g_example_error;

static inline __attribute__((always_inline))
void hrt_timing_stats_record(volatile hrt_timing_stats_t *s, uint32_t value) {
    if (s->count >= g_timing_target_samples) return;
    if (value < s->min) s->min = value;
    if (value > s->max) s->max = value;
    s->sum += value;
    s->count++;
    s->avg = (uint32_t)(s->sum / s->count);
}

#endif /* HARDRT_DWT_TIMING_SHARED_H */
