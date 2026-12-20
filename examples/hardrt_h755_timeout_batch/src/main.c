/* SPDX-License-Identifier: Apache-2.0 */
/* Opt-in Cortex-M7 batch expiry: semaphore vs contended timed mutex PI.
 * Synthetic software-pended TIM2 tick, instrumented BASEPRI, NOT WCET.
 * Single controller/owner + W actual priority-zero timed waiters. */
#include <stddef.h>
#include <stdint.h>
#include "hardrt.h"
#include "hardrt_kernel.h" /* diagnostic-only PI effective-priority assertion */
#include "stm32h7xx.h"

#ifndef HRT_TIMEOUT_BATCH_WAITERS
#define HRT_TIMEOUT_BATCH_WAITERS 1u
#endif
#ifndef HRT_TIMEOUT_BATCH_SAMPLES
#define HRT_TIMEOUT_BATCH_SAMPLES 10000u
#endif
#ifndef HRT_TIMEOUT_BATCH_MUTEX
#define HRT_TIMEOUT_BATCH_MUTEX 0u
#endif
#if HRT_TIMEOUT_BATCH_WAITERS < 1u || HRT_TIMEOUT_BATCH_WAITERS > 32u
#error "Batch size must be 1..32"
#endif
#if HRT_TIMEOUT_BATCH_MUTEX != 0u && HRT_TIMEOUT_BATCH_MUTEX != 1u
#error "Batch primitive must be sem=0 or mutex=1"
#endif
#if HARDRT_APP_MAX_TASKS < HRT_TIMEOUT_BATCH_WAITERS + 1u
#error "Batch needs W actual waiters plus one controller"
#endif
#if HARDRT_MAX_PRIO < 3u
#error "Batch needs priority classes 0,1,2"
#endif

#define DWT_DEMCR   (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL    (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT  (*(volatile uint32_t *)0xE0001004u)
#define STACK_WORDS 512u

extern uint32_t SystemCoreClock;
extern void SystemInit(void);
extern volatile uint32_t hrt__bench_cs_last_cycles;
extern volatile uint32_t hrt__bench_cs_outer_count;
extern volatile uint32_t hrt__bench_cs_bracket_last_cycles;
extern volatile uint32_t hrt__bench_cs_bracket_outer_count;
extern volatile uint32_t hrt__bench_cs_last_prev_basepri;
extern volatile uint32_t hrt__bench_cs_last_restored_basepri;
extern volatile uint32_t hrt__bench_pi_donate_count;
extern volatile uint64_t hrt__bench_pi_donate_sum;
extern volatile uint32_t hrt__bench_pi_donate_min;
extern volatile uint32_t hrt__bench_pi_donate_max;
extern volatile uint32_t hrt__bench_pi_withdraw_count;
extern volatile uint64_t hrt__bench_pi_withdraw_sum;
extern volatile uint32_t hrt__bench_pi_withdraw_min;
extern volatile uint32_t hrt__bench_pi_withdraw_max;

typedef struct {
    uint32_t error;              /* +0 */
    uint32_t core_hz;            /* +4 */
    uint32_t waiters;            /* +8 */
    uint32_t samples;            /* +12 */
    uint32_t mode_mutex;         /* +16 */
    uint32_t irq_count;          /* +20 */
    uint32_t timeout_wakes;      /* +24 */
    uint32_t rearmed_waiters;    /* +28 */
    uint32_t owner_id;           /* +32 */
    uint32_t final_tick;         /* +36 */
    uint32_t masked_min;         /* +40 */
    uint32_t masked_avg;         /* +44 */
    uint32_t masked_max;         /* +48 */
    uint32_t bracket_min;        /* +52 */
    uint32_t bracket_avg;        /* +56 */
    uint32_t bracket_max;        /* +60 */
    uint32_t masked_count;       /* +64 */
    uint32_t bracket_count;      /* +68 */
    uint32_t pre_basepri;        /* +72 */
    uint32_t restored_basepri;   /* +76 */
    uint32_t owner_prio_pre;     /* +80 */
    uint32_t owner_prio_post;    /* +84 */
    uint32_t donate_count;       /* +88 */
    uint32_t donate_min;         /* +92 */
    uint32_t donate_avg;         /* +96 */
    uint32_t donate_max;         /* +100 */
    uint32_t withdraw_count;     /* +104 */
    uint32_t withdraw_min;       /* +108 */
    uint32_t withdraw_avg;       /* +112 */
    uint32_t withdraw_max;       /* +116 */
} batch_result_t;
_Static_assert(sizeof(batch_result_t) == 120u, "batch result ABI");
_Static_assert(offsetof(batch_result_t, masked_min) == 40u,
               "batch result timing ABI");

typedef struct {
    uint64_t sum;
    uint32_t count;
    uint32_t min;
    uint32_t max;
} stats_t;

static uint32_t g_waiter_stacks[HRT_TIMEOUT_BATCH_WAITERS][STACK_WORDS]
    __attribute__((aligned(8)));
static uint32_t g_controller_stack[STACK_WORDS] __attribute__((aligned(8)));
static hrt_mutex_t g_mutex;
static hrt_sem_t g_sem;
static stats_t g_inner, g_bracket;
static volatile uint32_t g_error, g_irq_count, g_timeout_wakes;
static volatile uint32_t g_owner_pre, g_owner_post;
static volatile int g_controller_id = -1;
static volatile batch_result_t g_result;

__attribute__((noinline, used))
void batch_timeout_emit(const volatile batch_result_t *record) {
    __asm volatile("" :: "r"(record) : "memory");
    for (;;) __asm volatile("wfi");
}

static void finish(uint32_t error) {
    g_result.error = error != 0u ? error : g_error;
    g_result.core_hz = SystemCoreClock;
    g_result.waiters = HRT_TIMEOUT_BATCH_WAITERS;
    g_result.samples = HRT_TIMEOUT_BATCH_SAMPLES;
    g_result.mode_mutex = HRT_TIMEOUT_BATCH_MUTEX;
    g_result.irq_count = g_irq_count;
    g_result.timeout_wakes = g_timeout_wakes;
    g_result.rearmed_waiters = HRT_TIMEOUT_BATCH_MUTEX ?
        g_mutex.count_wait : g_sem.count_wait;
    g_result.owner_id = (uint32_t)g_controller_id;
    g_result.final_tick = hrt_tick_now();
    g_result.masked_min = g_inner.count ? g_inner.min : 0u;
    g_result.masked_avg = g_inner.count ?
        (uint32_t)(g_inner.sum / g_inner.count) : 0u;
    g_result.masked_max = g_inner.max;
    g_result.bracket_min = g_bracket.count ? g_bracket.min : 0u;
    g_result.bracket_avg = g_bracket.count ?
        (uint32_t)(g_bracket.sum / g_bracket.count) : 0u;
    g_result.bracket_max = g_bracket.max;
    g_result.masked_count = g_inner.count;
    g_result.bracket_count = g_bracket.count;
    g_result.pre_basepri = hrt__bench_cs_last_prev_basepri;
    g_result.restored_basepri = hrt__bench_cs_last_restored_basepri;
    g_result.owner_prio_pre = g_owner_pre;
    g_result.owner_prio_post = g_owner_post;
    g_result.donate_count = hrt__bench_pi_donate_count;
    g_result.donate_min = hrt__bench_pi_donate_min;
    g_result.donate_avg = hrt__bench_pi_donate_count ?
        (uint32_t)(hrt__bench_pi_donate_sum /
                   hrt__bench_pi_donate_count) : 0u;
    g_result.donate_max = hrt__bench_pi_donate_max;
    g_result.withdraw_count = hrt__bench_pi_withdraw_count;
    g_result.withdraw_min = hrt__bench_pi_withdraw_min;
    g_result.withdraw_avg = hrt__bench_pi_withdraw_count ?
        (uint32_t)(hrt__bench_pi_withdraw_sum /
                   hrt__bench_pi_withdraw_count) : 0u;
    g_result.withdraw_max = hrt__bench_pi_withdraw_max;

    if (g_result.error == 0u &&
        (g_irq_count != HRT_TIMEOUT_BATCH_SAMPLES ||
         g_timeout_wakes != HRT_TIMEOUT_BATCH_SAMPLES *
                            HRT_TIMEOUT_BATCH_WAITERS ||
         g_result.rearmed_waiters != HRT_TIMEOUT_BATCH_WAITERS ||
         g_result.final_tick != HRT_TIMEOUT_BATCH_SAMPLES ||
         g_inner.count != HRT_TIMEOUT_BATCH_SAMPLES ||
         g_bracket.count != HRT_TIMEOUT_BATCH_SAMPLES ||
         g_result.masked_min == 0u ||
         g_result.masked_min > g_result.masked_avg ||
         g_result.masked_avg > g_result.masked_max ||
         g_result.bracket_min < g_result.masked_min ||
         g_result.bracket_avg < g_result.masked_avg ||
         g_result.bracket_max < g_result.masked_max ||
         g_result.bracket_min > g_result.bracket_avg ||
         g_result.bracket_avg > g_result.bracket_max ||
         g_result.pre_basepri != 0u ||
         g_result.restored_basepri != 0u ||
         g_result.owner_prio_pre != (HRT_TIMEOUT_BATCH_MUTEX ? 0u : 2u) ||
         g_result.owner_prio_post != 2u ||
         (HRT_TIMEOUT_BATCH_MUTEX &&
          (!g_mutex.locked || g_mutex.owner != g_controller_id ||
           g_result.donate_count != HRT_TIMEOUT_BATCH_WAITERS *
                                    (HRT_TIMEOUT_BATCH_SAMPLES + 1u) ||
           g_result.withdraw_count != HRT_TIMEOUT_BATCH_WAITERS *
                                      HRT_TIMEOUT_BATCH_SAMPLES ||
           g_result.donate_min == 0u ||
           g_result.donate_min > g_result.donate_avg ||
           g_result.donate_avg > g_result.donate_max ||
           g_result.withdraw_min == 0u ||
           g_result.withdraw_min > g_result.withdraw_avg ||
           g_result.withdraw_avg > g_result.withdraw_max)) ||
         (!HRT_TIMEOUT_BATCH_MUTEX &&
          (g_result.donate_count != 0u ||
           g_result.withdraw_count != 0u))))

        g_result.error = 90u;
    NVIC_DisableIRQ(TIM2_IRQn);
    batch_timeout_emit(&g_result);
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
    const uint32_t bracket_before = hrt__bench_cs_bracket_outer_count;
    const uint32_t first_tick = hrt_tick_now();
    if (g_error != 0u ||
        (HRT_TIMEOUT_BATCH_MUTEX ?
         g_mutex.count_wait : g_sem.count_wait) != HRT_TIMEOUT_BATCH_WAITERS) {
        g_error = 50u;
        return;
    }
    const uint32_t pi_before = hrt__tcb(g_controller_id)->prio;
    if (pi_before != (HRT_TIMEOUT_BATCH_MUTEX ? 0u : 2u)) {
        g_error = 51u;
        return;
    }
    hrt_tick_from_isr();
    const uint32_t pi_after = hrt__tcb(g_controller_id)->prio;
    if (hrt_tick_now() != first_tick + 1u ||
        hrt__bench_cs_outer_count != before + 1u ||
        hrt__bench_cs_bracket_outer_count != bracket_before + 1u ||
        (HRT_TIMEOUT_BATCH_MUTEX ?
         g_mutex.count_wait : g_sem.count_wait) != 0u ||
        pi_after != 2u) {
        g_error = 52u;
        return;
    }
    const uint32_t inner = hrt__bench_cs_last_cycles;
    const uint32_t bracket = hrt__bench_cs_bracket_last_cycles;
    if (inner == 0u || bracket < inner ||
        hrt__bench_cs_last_prev_basepri != 0u ||
        hrt__bench_cs_last_restored_basepri != 0u) {
        g_error = 53u;
        return;
    }
    if (inner < g_inner.min) g_inner.min = inner;
    if (inner > g_inner.max) g_inner.max = inner;
    g_inner.sum += inner;
    g_inner.count++;
    if (bracket < g_bracket.min) g_bracket.min = bracket;
    if (bracket > g_bracket.max) g_bracket.max = bracket;
    g_bracket.sum += bracket;
    g_bracket.count++;
    g_owner_pre = pi_before;
    g_owner_post = pi_after;
    g_irq_count++;
}

static void waiter_task(void *arg) {
    (void)arg;
    for (;;) {
        const hrt_tick_t deadline = hrt_tick_now() + 1u;
        const hrt_wait_result_t result = HRT_TIMEOUT_BATCH_MUTEX ?
            hrt_mutex_lock_until(&g_mutex, deadline) :
            hrt_sem_take_until(&g_sem, deadline);
        if (result != HRT_WAIT_TIMEOUT) fail(61u);
        g_timeout_wakes++;
    }
}

static void controller_task(void *arg) {
    (void)arg;
    g_controller_id = hrt__get_current();
    if (g_controller_id < 0) fail(71u);
    if (HRT_TIMEOUT_BATCH_MUTEX && hrt_mutex_lock(&g_mutex) != 0)
        fail(72u);

    const hrt_task_attr_t waiter_attr = {
        .priority = HRT_PRIO0, .timeslice = 0u
    };
    for (uint32_t i = 0u; i < HRT_TIMEOUT_BATCH_WAITERS; ++i) {
        if (hrt_create_task(waiter_task, (void *)(uintptr_t)i,
                            g_waiter_stacks[i], STACK_WORDS,
                            &waiter_attr) < 0)
            fail(73u);
        /* Mutex PI may boost this owner to priority 0 after the first
         * waiter blocks. Later created priority-0 waiters are peers and
         * do NOT necessarily preempt the owner automatically. Yield once
         * after each publication so each actually joins the mutex wait
         * queue before the first timed-expiry batch begins. */
        hrt_yield();
    }

    for (uint32_t sample = 0u; sample < HRT_TIMEOUT_BATCH_SAMPLES; ++sample) {
        if (g_error != 0u ||
            g_irq_count != sample ||
            g_timeout_wakes != sample * HRT_TIMEOUT_BATCH_WAITERS ||
            hrt_tick_now() != sample ||
            (HRT_TIMEOUT_BATCH_MUTEX ?
             g_mutex.count_wait : g_sem.count_wait) != HRT_TIMEOUT_BATCH_WAITERS ||
            hrt__tcb(g_controller_id)->prio !=
                (HRT_TIMEOUT_BATCH_MUTEX ? 0u : 2u)) {
            fail(74u);
        }
        NVIC_SetPendingIRQ(TIM2_IRQn);
        __asm volatile("dsb 0xF" ::: "memory");
        __asm volatile("isb 0xF" ::: "memory");
        /* IRQ publishes K timeouts, then all high priority waiters return,
         * record TIMEOUT and arm next absolute tick before owner resumes. */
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
    g_inner.min = UINT32_MAX;
    g_bracket.min = UINT32_MAX;
    hrt_sem_init(&g_sem, 0u);
    hrt_mutex_init(&g_mutex);
    const hrt_config_t config = {
        .tick_hz = 1000u,
        .policy = HRT_SCHED_PRIORITY,
        .default_slice = 0u,
        .core_hz = SystemCoreClock,
        .tick_src = HRT_TICK_EXTERNAL
    };
    if (hrt_init(&config) != HRT_OK) fail(2u);
    const hrt_task_attr_t controller_attr = {
        .priority = HRT_PRIO2, .timeslice = 0u
    };
    if (hrt_create_task(controller_task, NULL,
                        g_controller_stack, STACK_WORDS,
                        &controller_attr) < 0)
        fail(3u);
    /* TIM2 peripheral disabled; software-pended kernel-aware NVIC IRQ. */
    NVIC_SetPriority(TIM2_IRQn, 12u);
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_EnableIRQ(TIM2_IRQn);
    hrt_start();
    fail(4u);
    return 1;
}
