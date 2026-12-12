/* SPDX-License-Identifier: Apache-2.0 */
/* Instrumented kernel, synthetic timed event mass-wake, NOT WCET. */
#include <stddef.h>
#include <stdint.h>

#include "hardrt.h"
#include "hardrt_event.h"
#include "stm32h7xx.h"

#ifndef HRT_EVENT_TIMED_WAITERS
#define HRT_EVENT_TIMED_WAITERS 1u
#endif
#ifndef HRT_EVENT_TIMED_SAMPLES
#define HRT_EVENT_TIMED_SAMPLES 10000u
#endif
#ifndef HRT_EVENT_TIMED_ADVERSE_ORDER
#define HRT_EVENT_TIMED_ADVERSE_ORDER 0u
#endif
#if HRT_EVENT_TIMED_ADVERSE_ORDER != 0u && HRT_EVENT_TIMED_ADVERSE_ORDER != 1u
#error "Timed event adverse deadline order must be 0 or 1"
#endif
#if HRT_EVENT_TIMED_WAITERS < 1u || HRT_EVENT_TIMED_WAITERS > 32u
#error "Timed event profiling supports 1..32 waiters"
#endif
#if HRT_EVENT_TIMED_SAMPLES < 1u
#error "Timed event profiling sample count must be positive"
#endif
#if HARDRT_APP_MAX_TASKS < HRT_EVENT_TIMED_WAITERS + 1u
#error "A dedicated controller task is required in addition to waiters"
#endif

#define DWT_DEMCR   (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL    (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT  (*(volatile uint32_t *)0xE0001004u)
#define STACK_WORDS 512u
/* No actual external tick source is driven in this diagnostic. Deadline is
 * future relative to tick 0 and never expires. Matched wakeups must unlink
 * from the static delta queue while each event-set critical section runs. */
#define WAIT_DEADLINE ((hrt_tick_t)1000000u)
#define DEADLINE_SEPARATION 32u
/* With no tick activity and monotonically descending (registration-order)
 * deadlines, newest timeout is inserted at delta-head, oldest at tail.
 * Event wake visits FIFO registration order, hence remove tail->head and
 * traverse W+(W-1)+...+1 timeout nodes per bulk wake (source-dependent). */

extern uint32_t SystemCoreClock;
extern void SystemInit(void);
/* Private diagnostic port hooks, only present when compiled with the
 * opt-in HARDRT_CORTEXM_CRIT_PROFILE=ON flag. */
extern volatile uint32_t hrt__bench_cs_last_cycles;
extern volatile uint32_t hrt__bench_cs_outer_count;
extern volatile uint32_t hrt__bench_cs_bracket_last_cycles;
extern volatile uint32_t hrt__bench_cs_bracket_outer_count;
extern volatile uint32_t hrt__bench_cs_last_prev_basepri;
extern volatile uint32_t hrt__bench_cs_last_restored_basepri;

typedef struct {
    uint32_t error;               /* +0 */
    uint32_t core_hz;             /* +4 */
    uint32_t waiters;             /* +8 */
    uint32_t samples;             /* +12 */
    uint32_t irq_count;           /* +16 */
    uint32_t wake_count;          /* +20 */
    uint32_t event_wait_count;    /* +24 */
    uint32_t masked_min;          /* +28 */
    uint32_t masked_avg;          /* +32 */
    uint32_t masked_max;          /* +36 */
    uint32_t port_profiled;       /* +40 */
    uint32_t event_bits;          /* +44 */
    uint32_t adverse_order;       /* +48 */
    uint32_t bracket_min;         /* +52 */
    uint32_t bracket_avg;         /* +56 */
    uint32_t bracket_max;         /* +60 */
    uint32_t bracket_profiled;    /* +64 */
    uint32_t initial_basepri;     /* +68 */
    uint32_t restored_basepri;    /* +72 */
} event_timing_result_t;
_Static_assert(offsetof(event_timing_result_t, masked_min) == 28u,
               "timed event diagnostic result ABI");
_Static_assert(offsetof(event_timing_result_t, bracket_min) == 52u,
               "timed event diagnostic bracket result ABI");
_Static_assert(sizeof(event_timing_result_t) == 76u,
               "timed event diagnostic result ABI");

typedef struct {
    uint64_t sum;
    uint32_t count;
    uint32_t min;
    uint32_t max;
} stats_t;

static uint32_t waiter_stacks[HRT_EVENT_TIMED_WAITERS][STACK_WORDS]
    __attribute__((aligned(8)));
static uint32_t controller_stack[STACK_WORDS] __attribute__((aligned(8)));
static hrt_event_t g_event;
static stats_t g_masked;
static stats_t g_bracket;
static volatile uint32_t g_wake_count;
static volatile uint32_t g_irq_count;
static volatile uint32_t g_error;
static volatile event_timing_result_t g_result;

static inline void barrier(void) {
    __asm volatile("dsb 0xF" ::: "memory");
    __asm volatile("isb 0xF" ::: "memory");
}

__attribute__((noinline, used))
void event_mask_timing_emit(const volatile event_timing_result_t *record) {
    __asm volatile("" :: "r"(record) : "memory");
    for (;;) __asm volatile("wfi");
}

static void finish(uint32_t error) {
    g_result.error = error != 0u ? error : g_error;
    g_result.core_hz = SystemCoreClock;
    g_result.waiters = HRT_EVENT_TIMED_WAITERS;
    g_result.samples = HRT_EVENT_TIMED_SAMPLES;
    g_result.irq_count = g_irq_count;
    g_result.wake_count = g_wake_count;
    g_result.event_wait_count = g_event.wait_count;
    g_result.masked_min = g_masked.count == 0u ? 0u : g_masked.min;
    g_result.masked_avg = g_masked.count == 0u ? 0u :
        (uint32_t)(g_masked.sum / g_masked.count);
    g_result.masked_max = g_masked.max;
    g_result.port_profiled = g_masked.count;
    g_result.event_bits = g_event.bits;
    g_result.adverse_order = HRT_EVENT_TIMED_ADVERSE_ORDER;
    g_result.bracket_min = g_bracket.count == 0u ? 0u : g_bracket.min;
    g_result.bracket_avg = g_bracket.count == 0u ? 0u :
        (uint32_t)(g_bracket.sum / g_bracket.count);
    g_result.bracket_max = g_bracket.max;
    g_result.bracket_profiled = g_bracket.count;
    g_result.initial_basepri = hrt__bench_cs_last_prev_basepri;
    g_result.restored_basepri = hrt__bench_cs_last_restored_basepri;

    if (g_result.error == 0u &&
        (g_irq_count != HRT_EVENT_TIMED_SAMPLES ||
         g_wake_count != HRT_EVENT_TIMED_SAMPLES * HRT_EVENT_TIMED_WAITERS ||
         g_masked.count != HRT_EVENT_TIMED_SAMPLES ||
         g_bracket.count != HRT_EVENT_TIMED_SAMPLES ||
         g_event.wait_count != HRT_EVENT_TIMED_WAITERS ||
         g_event.bits != 0u ||
         g_result.masked_min == 0u ||
         g_result.masked_min > g_result.masked_avg ||
         g_result.masked_avg > g_result.masked_max ||
         g_result.bracket_min < g_result.masked_min ||
         g_result.bracket_avg < g_result.masked_avg ||
         g_result.bracket_max < g_result.masked_max ||
         g_result.bracket_min > g_result.bracket_avg ||
         g_result.bracket_avg > g_result.bracket_max ||
         g_result.initial_basepri != 0u ||
         g_result.restored_basepri != 0u))
        g_result.error = 90u;
    NVIC_DisableIRQ(TIM2_IRQn);
    event_mask_timing_emit(&g_result);
}
static void fail(uint32_t error) { finish(error); }

static void hold_cm4(void) {
#define RCC_BASE_NEW   0x58024400UL
#define RCC_GCR        (*(volatile uint32_t *)(RCC_BASE_NEW + 0x0u))
#define RCC_GRSTCSETR  (*(volatile uint32_t *)(RCC_BASE_NEW + 0x8u))
    RCC_GCR &= ~1u;
    RCC_GRSTCSETR = 1u;
}

void TIM2_IRQHandler(void) {
    const uint32_t before = hrt__bench_cs_outer_count;
    const uint32_t before_bracket = hrt__bench_cs_bracket_outer_count;
    if (g_event.wait_count != HRT_EVENT_TIMED_WAITERS ||
        g_event.bits != 0u || g_error != 0u) {
        g_error = 50u;
        return;
    }
    int need_switch = 0;
    const int rc = hrt_event_set_from_isr(&g_event, 0x1u, &need_switch);
    if (rc != 0 || need_switch == 0 ||
        hrt__bench_cs_outer_count != before + 1u ||
        hrt__bench_cs_bracket_outer_count != before_bracket + 1u ||
        g_event.wait_count != 0u || g_event.bits != 0u) {
        g_error = 51u;
        return;
    }
    const uint32_t masked = hrt__bench_cs_last_cycles;
    const uint32_t bracket = hrt__bench_cs_bracket_last_cycles;
    if (masked == 0u || bracket < masked ||
        hrt__bench_cs_last_prev_basepri != 0u ||
        hrt__bench_cs_last_restored_basepri != 0u) {
        g_error = 52u;
        return;
    }
    if (bracket < g_bracket.min) g_bracket.min = bracket;
    if (bracket > g_bracket.max) g_bracket.max = bracket;
    g_bracket.sum += bracket;
    g_bracket.count++;
    if (masked < g_masked.min) g_masked.min = masked;
    if (masked > g_masked.max) g_masked.max = masked;
    g_masked.sum += masked;
    g_masked.count++;
    g_irq_count++;
}

static void waiter_task(void *arg) {
    const uint32_t waiter_index = (uint32_t)(uintptr_t)arg;
    if (waiter_index >= HRT_EVENT_TIMED_WAITERS) fail(62u);
    const hrt_tick_t deadline = HRT_EVENT_TIMED_ADVERSE_ORDER ?
        WAIT_DEADLINE + (HRT_EVENT_TIMED_WAITERS - waiter_index) *
                             DEADLINE_SEPARATION : WAIT_DEADLINE;
    for (;;) {
        hrt_event_bits_t matched = 0u;
        const hrt_wait_result_t result =
            hrt_event_wait_until(&g_event, 0x1u,
                                 (unsigned)HRT_EVENT_CLEAR_ON_EXIT,
                                 deadline, &matched);
        if (result != HRT_WAIT_OK || matched != 0x1u) fail(61u);
        g_wake_count++;
    }
}

static void controller_task(void *arg) {
    (void)arg;
    for (uint32_t n = 0u; n < HRT_EVENT_TIMED_SAMPLES; ++n) {
        /* Controller has lower priority than every waiter, so it only
         * executes after all woken waiters have re-blocked on the event. */
        if (g_error != 0u || g_event.wait_count != HRT_EVENT_TIMED_WAITERS ||
            g_event.bits != 0u || g_wake_count != n * HRT_EVENT_TIMED_WAITERS ||
            g_irq_count != n) {
            fail(70u);
        }
#if HRT_EVENT_TIMED_ADVERSE_ORDER
        /* The timer queue is sorted by deadline while this event FIFO is
         * guaranteed to be registration order 0,1,...,W-1. Thus the event
         * set unlinks waiters in reverse timer-queue traversal order. */
        for (uint32_t i = 0u; i < HRT_EVENT_TIMED_WAITERS; ++i) {
            if (g_event.wait_q[i] != i) fail(71u);
        }
#endif
        NVIC_SetPendingIRQ(TIM2_IRQn);
        barrier();
        /* On exception return, the ready higher-priority waiters run before
         * this task resumes. The *next* iteration therefore sees W rearmed. */
    }
    finish(0u);
}

int main(void) {
    SystemInit();
    hold_cm4();
    DWT_DEMCR |= (1u << 24);
    DWT_CYCCNT = 0u;
    DWT_CTRL |= 1u;
    if ((DWT_CTRL & 1u) == 0u) fail(1u);
    g_masked.min = UINT32_MAX;
    g_bracket.min = UINT32_MAX;
    hrt_event_init(&g_event);

    const hrt_config_t config = {
        .tick_hz = 1000u,
        .policy = HRT_SCHED_PRIORITY,
        .default_slice = 0u,
        .core_hz = SystemCoreClock,
        .tick_src = HRT_TICK_EXTERNAL
    };
    if (hrt_init(&config) != HRT_OK) fail(2u);

    const hrt_task_attr_t waiter_attr = {
        .priority = HRT_PRIO0, .timeslice = 0u
    };
    const hrt_task_attr_t controller_attr = {
        .priority = HRT_PRIO1, .timeslice = 0u
    };
    for (uint32_t i = 0u; i < HRT_EVENT_TIMED_WAITERS; ++i) {
        if (hrt_create_task(waiter_task, (void *)(uintptr_t)i,
                            waiter_stacks[i], STACK_WORDS,
                            &waiter_attr) < 0)
            fail(10u + i);
    }
    if (hrt_create_task(controller_task, NULL, controller_stack,
                        STACK_WORDS, &controller_attr) < 0)
        fail(45u);

    /* Low-priority kernel-aware ISR; no actual TIM2 peripheral configured. */
    NVIC_SetPriority(TIM2_IRQn, 12u);
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_EnableIRQ(TIM2_IRQn);
    hrt_start();
    fail(46u);
    return 1;
}
