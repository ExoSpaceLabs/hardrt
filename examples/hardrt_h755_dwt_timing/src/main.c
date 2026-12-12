#include <stddef.h>
#include <stdint.h>

#include "hardrt.h"
#include "hardrt_event.h"
#include "hardrt_notify.h"
#include "hardrt_sem.h"
#include "hardrt_mutex.h"
#include "stm32h7xx.h"
#include "timing_shared.h"

#define DEMCR      (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL   (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

typedef struct {
    uint32_t case_id;
    uint32_t event_hz;
    uint32_t target_samples;
    uint32_t core_hz;
    uint32_t tim2_psc;
    uint32_t tim2_arr;
    uint32_t min_cycles;
    uint32_t avg_cycles;
    uint32_t max_cycles;
    uint32_t count;
    uint32_t sum_lo;
    uint32_t sum_hi;
    uint32_t error;

    /* Scheduler/PendSV breakdown. The first 52 bytes above remain compatible
       with the existing timing result ABI for all timing cases. */
    uint32_t pendsv_save_min;
    uint32_t pendsv_save_avg;
    uint32_t pendsv_save_max;
    uint32_t pendsv_restore_min;
    uint32_t pendsv_restore_avg;
    uint32_t pendsv_restore_max;
    uint32_t pendsv_software_min;
    uint32_t pendsv_software_avg;
    uint32_t pendsv_software_max;
    uint32_t pendsv_to_task_min;
    uint32_t pendsv_to_task_avg;
    uint32_t pendsv_to_task_max;

    /* Signal profiling extension. */
    uint32_t signal_waiters;
    uint32_t expected_wakes_per_sample;
    uint32_t observed_wakes;

    /* v0.7 diagnostic extension, appended without shifting existing fields. */
    uint32_t irq_tail_to_pendsv_min;
    uint32_t irq_tail_to_pendsv_avg;
    uint32_t irq_tail_to_pendsv_max;

    /* Diagnostic higher-priority IRQ A/B comparison (append-only ABI). */
    uint32_t hp_irq_count;
    uint32_t hp_work_iterations;
    uint32_t hp_irq_min_cycles;
    uint32_t hp_irq_avg_cycles;
    uint32_t hp_irq_max_cycles;
} hrt_timing_result_t;

_Static_assert(offsetof(hrt_timing_result_t, case_id) == 0u, "timing result ABI");
_Static_assert(offsetof(hrt_timing_result_t, count) == 36u, "timing result ABI");
_Static_assert(offsetof(hrt_timing_result_t, sum_lo) == 40u, "timing result ABI");
_Static_assert(offsetof(hrt_timing_result_t, error) == 48u, "timing result ABI");
_Static_assert(offsetof(hrt_timing_result_t, pendsv_save_min) == 52u, "timing breakdown ABI");
_Static_assert(offsetof(hrt_timing_result_t, signal_waiters) == 100u, "signal timing ABI");
_Static_assert(offsetof(hrt_timing_result_t, irq_tail_to_pendsv_min) == 112u,
               "irq-to-PendSV timing ABI");
_Static_assert(offsetof(hrt_timing_result_t, hp_irq_count) == 124u,
               "IRQ interference timing ABI");
_Static_assert(sizeof(hrt_timing_result_t) == 144u, "v0.7 timing ABI");

volatile hrt_timing_stats_t g_timing_stats;
volatile uint32_t g_timing_start_cycles = 0;
volatile uint32_t g_timing_case_id = HRT_TIMING_CASE_ID;
volatile uint32_t g_timing_event_hz = HRT_TIMING_EVENT_HZ;
volatile uint32_t g_timing_target_samples = HRT_TIMING_TARGET_SAMPLES;
volatile uint32_t g_timing_signal_waiters = HRT_TIMING_SIGNAL_WAITERS;
volatile uint32_t g_example_error = 0;

/* Diagnostic PendSV exchange variables. These are global because the timing
   assembly handler references them directly. */
volatile uint32_t g_pendsv_measure_armed = 0;
volatile uint32_t g_pendsv_sample_ready = 0;
volatile uint32_t g_pendsv_entry_cycles = 0;
volatile uint32_t g_pendsv_irq_tail_cycles = 0;
volatile uint32_t g_pendsv_save_cycles = 0;
volatile uint32_t g_pendsv_scheduler_cycles = 0;
volatile uint32_t g_pendsv_restore_cycles = 0;
volatile uint32_t g_pendsv_software_cycles = 0;
/* Private scheduler profile writes these values around READY selection. */
volatile uint32_t g_ready_pick_start_cycles = 0u;
volatile uint32_t g_ready_pick_cycles = 0u;

static volatile hrt_timing_stats_t g_pendsv_save_stats;
static volatile hrt_timing_stats_t g_pendsv_restore_stats;
static volatile hrt_timing_stats_t g_pendsv_software_stats;
static volatile hrt_timing_stats_t g_pendsv_to_task_stats;
static volatile hrt_timing_stats_t g_irq_tail_to_pendsv_stats;
static volatile hrt_timing_stats_t g_hp_irq_stats;
static volatile uint32_t g_hp_irq_count = 0u;
static volatile uint32_t g_hp_irq_sink = 0u;

#define HP_IRQ_WORK_ITERATIONS 128u

static volatile uint32_t tim2_psc_dbg = 0;
static volatile uint32_t tim2_arr_dbg = 0;
static volatile hrt_timing_result_t g_timing_result;

static hrt_sem_t g_event_sem;
static hrt_event_t g_signal_event;
static volatile uint32_t g_latency_armed = 0;
static volatile uint32_t g_signal_wake_count = 0;
static volatile int g_notify_target = -1;
static volatile uint32_t g_yield_start_cycles = 0u;
static volatile uint32_t g_yield_armed = 0u;
static volatile uint32_t g_yield_warmed = 0u;
/* Task-context semaphore and contended-mutex handoff scenarios. */
static hrt_sem_t g_handoff_gate;
static hrt_mutex_t g_handoff_mutex;
static volatile uint32_t g_handoff_start = 0u;
static volatile uint32_t g_handoff_armed = 0u;
static volatile uint32_t g_handoff_warmed = 0u;
static int g_handoff_high_id = -1;

#define STACK_WORDS 1024
#define SIGNAL_WAITER_STACK_WORDS 384
static uint32_t g_latency_stack[STACK_WORDS] __attribute__((aligned(8)));
static uint32_t g_starter_stack[STACK_WORDS] __attribute__((aligned(8)));
static uint32_t g_signal_waiter_stacks[HRT_TIMING_SIGNAL_WAITERS][SIGNAL_WAITER_STACK_WORDS]
    __attribute__((aligned(8)));
static uint32_t g_signal_waiter_ids[HRT_TIMING_SIGNAL_WAITERS];

extern void SystemInit(void);
extern uint32_t SystemCoreClock;

static inline uint32_t cycles_now(void) {
    return DWT_CYCCNT;
}

static void dwt_init(void) {
    DEMCR |= (1u << 24);
    DWT_CYCCNT = 0;
    DWT_CTRL |= 1u;
}

static void stats_init(volatile hrt_timing_stats_t *s) {
    s->min = 0xFFFFFFFFu;
    s->max = 0u;
    s->avg = 0u;
    s->count = 0u;
    s->sum = 0u;
}

static uint32_t expected_wakes_per_sample(void) {
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE
    return 1u;
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ALL
    return HRT_TIMING_SIGNAL_WAITERS;
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_ISR_TO_TASK || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_WAKE
    return 1u;
#else
    return 0u;
#endif
}

__attribute__((noinline, used))
void timing_target_reached(const volatile hrt_timing_result_t *result) {
    /* The qualification debugger breaks at function entry and receives the
       fixed-layout result record in r0. Keep the pointer semantically live so
       Release optimization cannot discard the call argument. */
    __asm volatile("" : : "r"(result) : "memory");
    for (;;) __asm volatile("wfi");
}

__attribute__((noinline, used))
static void example_fail(uint32_t code) {
    g_example_error = code;
    __asm volatile("bkpt 0");
    for (;;) __asm volatile("wfi");
}

static void timing_finish(void) {
    const uint64_t sum = g_timing_stats.sum;

    g_timing_result.case_id = HRT_TIMING_CASE_ID;
    g_timing_result.event_hz = g_timing_event_hz;
    g_timing_result.target_samples = g_timing_target_samples;
    g_timing_result.core_hz = SystemCoreClock;
    g_timing_result.tim2_psc = tim2_psc_dbg;
    g_timing_result.tim2_arr = tim2_arr_dbg;
    g_timing_result.min_cycles = g_timing_stats.min;
    g_timing_result.avg_cycles = g_timing_stats.avg;
    g_timing_result.max_cycles = g_timing_stats.max;
    g_timing_result.count = g_timing_stats.count;
    g_timing_result.sum_lo = (uint32_t)sum;
    g_timing_result.sum_hi = (uint32_t)(sum >> 32u);
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SCHEDULER_DECISION
    /* A silent omission would otherwise make this optional extension appear
       qualified solely because the older scheduler counter completed. */
    if (g_irq_tail_to_pendsv_stats.count != g_timing_stats.count ||
        g_irq_tail_to_pendsv_stats.min > g_irq_tail_to_pendsv_stats.avg ||
        g_irq_tail_to_pendsv_stats.avg > g_irq_tail_to_pendsv_stats.max) {
        g_example_error = 92u;
    }
#endif
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
    if (g_hp_irq_count != g_timing_stats.count ||
        g_hp_irq_stats.count != g_timing_stats.count ||
        g_hp_irq_stats.min > g_hp_irq_stats.avg ||
        g_hp_irq_stats.avg > g_hp_irq_stats.max) {
        g_example_error = 111u;
    }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_BASELINE
    if (g_hp_irq_count != 0u || g_hp_irq_stats.count != 0u) {
        g_example_error = 112u;
    }
#endif
    g_timing_result.error = g_example_error;

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SCHEDULER_DECISION
    g_timing_result.pendsv_save_min = g_pendsv_save_stats.min;
    g_timing_result.pendsv_save_avg = g_pendsv_save_stats.avg;
    g_timing_result.pendsv_save_max = g_pendsv_save_stats.max;
    g_timing_result.pendsv_restore_min = g_pendsv_restore_stats.min;
    g_timing_result.pendsv_restore_avg = g_pendsv_restore_stats.avg;
    g_timing_result.pendsv_restore_max = g_pendsv_restore_stats.max;
    g_timing_result.pendsv_software_min = g_pendsv_software_stats.min;
    g_timing_result.pendsv_software_avg = g_pendsv_software_stats.avg;
    g_timing_result.pendsv_software_max = g_pendsv_software_stats.max;
    g_timing_result.pendsv_to_task_min = g_pendsv_to_task_stats.min;
    g_timing_result.pendsv_to_task_avg = g_pendsv_to_task_stats.avg;
    g_timing_result.pendsv_to_task_max = g_pendsv_to_task_stats.max;
#else
    g_timing_result.pendsv_save_min = 0u;
    g_timing_result.pendsv_save_avg = 0u;
    g_timing_result.pendsv_save_max = 0u;
    g_timing_result.pendsv_restore_min = 0u;
    g_timing_result.pendsv_restore_avg = 0u;
    g_timing_result.pendsv_restore_max = 0u;
    g_timing_result.pendsv_software_min = 0u;
    g_timing_result.pendsv_software_avg = 0u;
    g_timing_result.pendsv_software_max = 0u;
    g_timing_result.pendsv_to_task_min = 0u;
    g_timing_result.pendsv_to_task_avg = 0u;
    g_timing_result.pendsv_to_task_max = 0u;
#endif

#if HRT_TIMING_CASE_ID >= HRT_TIMING_CASE_EVENT_ISR_TO_TASK
    g_timing_result.signal_waiters = HRT_TIMING_SIGNAL_WAITERS;
    g_timing_result.expected_wakes_per_sample = expected_wakes_per_sample();
    g_timing_result.observed_wakes = g_signal_wake_count;
#else
    g_timing_result.signal_waiters = 0u;
    g_timing_result.expected_wakes_per_sample = 0u;
    g_timing_result.observed_wakes = 0u;
#endif

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SCHEDULER_DECISION
    g_timing_result.irq_tail_to_pendsv_min = g_irq_tail_to_pendsv_stats.min;
    g_timing_result.irq_tail_to_pendsv_avg = g_irq_tail_to_pendsv_stats.avg;
    g_timing_result.irq_tail_to_pendsv_max = g_irq_tail_to_pendsv_stats.max;
#else
    g_timing_result.irq_tail_to_pendsv_min = 0u;
    g_timing_result.irq_tail_to_pendsv_avg = 0u;
    g_timing_result.irq_tail_to_pendsv_max = 0u;
#endif

    g_timing_result.hp_irq_count = g_hp_irq_count;
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
    g_timing_result.hp_work_iterations = HP_IRQ_WORK_ITERATIONS;
    g_timing_result.hp_irq_min_cycles = g_hp_irq_stats.min;
    g_timing_result.hp_irq_avg_cycles = g_hp_irq_stats.avg;
    g_timing_result.hp_irq_max_cycles = g_hp_irq_stats.max;
#else
    g_timing_result.hp_work_iterations = 0u;
    g_timing_result.hp_irq_min_cycles = 0u;
    g_timing_result.hp_irq_avg_cycles = 0u;
    g_timing_result.hp_irq_max_cycles = 0u;
#endif

    timing_target_reached(&g_timing_result);
}

static inline void hold_cm4(void) {
#define RCC_BASE_NEW   0x58024400UL
#define RCC_GCR        (*(volatile uint32_t *)(RCC_BASE_NEW + 0x0))
#define RCC_GRSTCSETR  (*(volatile uint32_t *)(RCC_BASE_NEW + 0x8))
    RCC_GCR &= ~(1u << 0);
    RCC_GRSTCSETR = (1u << 0);
}

static void tim2_init_event(uint32_t hz) {
    RCC->APB1LENR |= RCC_APB1LENR_TIM2EN;
    __asm volatile("dsb 0xF" ::: "memory");

    RCC->APB1LRSTR |= RCC_APB1LRSTR_TIM2RST;
    RCC->APB1LRSTR &= ~RCC_APB1LRSTR_TIM2RST;

    const uint32_t tim_clk = SystemCoreClock / 2u;
    uint32_t psc = tim_clk / 1000000u;
    if (psc == 0u) psc = 1u;
    psc -= 1u;

    if (hz == 0u) hz = 1000u;
    uint32_t arr = 1000000u / hz;
    if (arr == 0u) arr = 1u;
    arr -= 1u;

    TIM2->PSC = psc;
    TIM2->ARR = arr;
    TIM2->EGR = TIM_EGR_UG;
    TIM2->SR = 0;
    TIM2->DIER = TIM_DIER_UIE;
    TIM2->CR1 = 0;

    tim2_psc_dbg = psc;
    tim2_arr_dbg = arr;

    NVIC_SetPriority(TIM2_IRQn, 12);
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_DisableIRQ(TIM2_IRQn);
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
    /* Artificially pended priority-5 TIM3 IRQ, not a TIM3 peripheral event.
       The handler makes no HardRT call and may preempt priority-12 TIM2. */
    NVIC_SetPriority(TIM3_IRQn, 5u);
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
#endif
}

static void tim2_arm_one_shot(void) {
    TIM2->CR1 &= ~TIM_CR1_CEN;
    TIM2->CNT = 0;
    TIM2->SR = 0;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_EnableIRQ(TIM2_IRQn);
    TIM2->CR1 |= TIM_CR1_CEN;
}

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
void TIM3_IRQHandler(void) {
    const uint32_t start = cycles_now();
    uint32_t value = g_hp_irq_sink;
    for (uint32_t i = 0u; i < HP_IRQ_WORK_ITERATIONS; ++i) {
        value = (value << 1u) ^ (value >> 7u) ^ i;
        __asm volatile("" : "+r"(value) :: "memory");
    }
    g_hp_irq_sink = value;
    const uint32_t elapsed = cycles_now() - start;
    hrt_timing_stats_record(&g_hp_irq_stats, elapsed);
    g_hp_irq_count++;
}
#endif

void TIM2_IRQHandler(void) {
    if ((TIM2->SR & TIM_SR_UIF) == 0u) return;

    TIM2->SR &= ~TIM_SR_UIF;
    TIM2->CR1 &= ~TIM_CR1_CEN;
    NVIC_DisableIRQ(TIM2_IRQn);

    if (g_timing_stats.count >= g_timing_target_samples) return;

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_BASELINE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
    g_timing_start_cycles = cycles_now();
    g_latency_armed = 1u;
    int should_switch = 0;
    if (hrt_sem_give_from_isr(&g_event_sem, &should_switch) != 0 ||
        should_switch == 0) g_example_error = 110u;
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
    /* The higher-priority IRQ nests AFTER the waiter is READY and PendSV
       has been requested, delaying actual task dispatch. */
    const uint32_t before = g_hp_irq_count;
    NVIC_SetPendingIRQ(TIM3_IRQn);
    __DSB();
    __ISB();
    if (g_hp_irq_count != before + 1u) g_example_error = 109u;
#endif
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_TO_TASK
    g_timing_start_cycles = cycles_now();
    g_latency_armed = 1u;
    int should_switch = 0;
    (void)hrt_sem_give_from_isr(&g_event_sem, &should_switch);
    (void)should_switch;
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SCHEDULER_DECISION || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_READY_SELECTION
    g_pendsv_sample_ready = 0u;
    g_pendsv_measure_armed = 1u;
    int should_switch = 0;
    (void)hrt_sem_give_from_isr(&g_event_sem, &should_switch);
    (void)should_switch;
    /* Last software timestamp in TIM2 before exception return. This is NOT
       an ISR-exit marker or a hardware event-to-ISR entry measurement. */
    g_pendsv_irq_tail_cycles = cycles_now();
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_ISR_TO_TASK
    g_timing_start_cycles = cycles_now();
    g_latency_armed = 1u;
    int should_switch = 0;
    if (hrt_event_set_from_isr(&g_signal_event, 0x1u, &should_switch) != 0 ||
        should_switch == 0) {
        g_example_error = 10u;
    }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK
    g_timing_start_cycles = cycles_now();
    g_latency_armed = 1u;
    int should_switch = 0;
    if (hrt_task_notify_from_isr(g_notify_target, 1u,
                                 HRT_NOTIFY_OVERWRITE, &should_switch) != 0 ||
        should_switch == 0) {
        g_example_error = 11u;
    }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ALL
    const uint32_t start = cycles_now();
    int should_switch = 0;
    const int rc = hrt_event_set_from_isr(&g_signal_event, 0x1u, &should_switch);
    const uint32_t end = cycles_now();
    hrt_timing_stats_record(&g_timing_stats, end - start);
    if (rc != 0) g_example_error = 12u;
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE
    if (should_switch != 0) g_example_error = 13u;
#else
    if (should_switch == 0) g_example_error = 14u;
#endif
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_NO_WAKE || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_WAKE
    const uint32_t start = cycles_now();
    int should_switch = 0;
    const int rc = hrt_task_notify_from_isr(g_notify_target, 1u,
                                            HRT_NOTIFY_OVERWRITE,
                                            &should_switch);
    const uint32_t end = cycles_now();
    hrt_timing_stats_record(&g_timing_stats, end - start);
    if (rc != 0) g_example_error = 15u;
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_NO_WAKE
    if (should_switch != 0) g_example_error = 16u;
#else
    if (should_switch == 0) g_example_error = 17u;
#endif
#else
    int should_switch = 0;
    (void)hrt_sem_give_from_isr(&g_event_sem, &should_switch);
    (void)should_switch;
#endif
}

static void latency_task(void *arg) {
    (void)arg;

    for (;;) {
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_ISR_TO_TASK
        hrt_event_bits_t matched = 0u;
        if (hrt_event_wait(&g_signal_event, 0x1u,
                           (unsigned)HRT_EVENT_CLEAR_ON_EXIT,
                           &matched) != 0 || matched != 0x1u) {
            example_fail(20u);
        }
        g_signal_wake_count++;
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_WAKE
        uint32_t value = 0u;
        if (hrt_task_notify_wait(0u, UINT32_MAX, &value) != 0 || value != 1u) {
            example_fail(21u);
        }
        g_signal_wake_count++;
#else
        (void)hrt_sem_take(&g_event_sem);
#endif

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_TO_TASK || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_ISR_TO_TASK || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_BASELINE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
        if (g_latency_armed != 0u) {
            const uint32_t end = cycles_now();
            g_latency_armed = 0u;
            hrt_timing_stats_record(&g_timing_stats, end - g_timing_start_cycles);
        }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_READY_TO_TASK
        {
            const uint32_t end = cycles_now();
            hrt_timing_stats_record(&g_timing_stats, end - g_timing_start_cycles);
        }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SCHEDULER_DECISION || \
      HRT_TIMING_CASE_ID == HRT_TIMING_CASE_READY_SELECTION
        if (g_pendsv_sample_ready != 0u) {
            const uint32_t task_end = cycles_now();
            g_pendsv_sample_ready = 0u;

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_READY_SELECTION
            /* Timed only around ready_pop()/READY candidate selection. */
            hrt_timing_stats_record(&g_timing_stats, g_ready_pick_cycles);
#else
            hrt_timing_stats_record(&g_pendsv_save_stats, g_pendsv_save_cycles);
            hrt_timing_stats_record(&g_timing_stats, g_pendsv_scheduler_cycles);
            hrt_timing_stats_record(&g_pendsv_restore_stats, g_pendsv_restore_cycles);
            hrt_timing_stats_record(&g_pendsv_software_stats, g_pendsv_software_cycles);
            hrt_timing_stats_record(&g_pendsv_to_task_stats,
                                    task_end - g_pendsv_entry_cycles);
            hrt_timing_stats_record(&g_irq_tail_to_pendsv_stats,
                                    g_pendsv_entry_cycles - g_pendsv_irq_tail_cycles);
#endif
        }
#endif

#if HRT_TIMING_CASE_ID != HRT_TIMING_CASE_NOTIFY_ISR_WAKE
        if (g_timing_stats.count >= g_timing_target_samples) {
            timing_finish();
        }

        /* One-shot re-arm leaves a full timer period for this task to block. */
        tim2_arm_one_shot();
#endif
    }
}

/* Measures a true task-to-task handoff, not an isolated PendSV duration.
   Both peers run at the same priority and explicit yield rotates FIFO order.
   No SysTick/TIM2 interrupt is configured in this image. */
static void yield_source_task(void *arg) {
    (void)arg;
    for (;;) {
        if (g_timing_stats.count >= g_timing_target_samples) timing_finish();
        g_yield_start_cycles = cycles_now();
        g_yield_armed = 1u;
        hrt_yield();
        if (g_yield_armed != 0u) example_fail(90u);
    }
}

static void yield_target_task(void *arg) {
    (void)arg;
    for (;;) {
        if (g_yield_armed == 0u) example_fail(91u);
        const uint32_t end = cycles_now();
        g_yield_armed = 0u;
        if (g_yield_warmed != 0u) {
            hrt_timing_stats_record(&g_timing_stats, end - g_yield_start_cycles);
        } else {
            /* First entry includes the peer's initial task trampoline.
               Exclude it from steady-state yield timing. */
            g_yield_warmed = 1u;
        }
        hrt_yield();
    }
}

static void handoff_high_task(void *arg) {
    (void)arg;
    for (;;) {
        if (hrt_sem_take(&g_handoff_gate) != 0) example_fail(93u);
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
        if (!g_handoff_mutex.locked) example_fail(94u);
        if (hrt_mutex_lock(&g_handoff_mutex) != 0) example_fail(95u);
        if (g_handoff_mutex.owner != g_handoff_high_id) example_fail(96u);
#endif
        if (g_handoff_armed == 0u) example_fail(97u);
        const uint32_t stop = cycles_now();
        g_handoff_armed = 0u;
        if (g_handoff_warmed != 0u) {
            hrt_timing_stats_record(&g_timing_stats, stop - g_handoff_start);
        } else {
            g_handoff_warmed = 1u;
        }
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
        if (hrt_mutex_unlock(&g_handoff_mutex) != 0) example_fail(98u);
#endif
        if (g_timing_stats.count >= g_timing_target_samples) timing_finish();
    }
}

static void handoff_low_task(void *arg) {
    (void)arg;
    for (;;) {
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
        if (hrt_mutex_lock(&g_handoff_mutex) != 0) example_fail(99u);
#endif
        /* The higher-priority task wakes and, for mutex, blocks on owner. */
        if (hrt_sem_give(&g_handoff_gate) != 0) example_fail(100u);
        if (g_handoff_armed != 0u) example_fail(101u);
        g_handoff_start = cycles_now();
        g_handoff_armed = 1u;
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
        if (hrt_mutex_unlock(&g_handoff_mutex) != 0) example_fail(102u);
#else
        /* For sem, start must be recorded BEFORE giving, rather than after.
           This path uses its own source timing sequence below. */
        example_fail(103u);
#endif
    }
}

static void semaphore_handoff_low_task(void *arg) {
    (void)arg;
    for (;;) {
        g_handoff_start = cycles_now();
        g_handoff_armed = 1u;
        if (hrt_sem_give(&g_handoff_gate) != 0) example_fail(104u);
        if (g_handoff_armed != 0u) example_fail(105u);
    }
}

static hrt_event_bits_t event_scan_mask(uint32_t waiter_index) {
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE
    (void)waiter_index;
    return 0x2u;
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE
    return waiter_index == 0u ? 0x1u : 0x2u;
#else
    (void)waiter_index;
    return 0x1u;
#endif
}

static void event_scan_waiter_task(void *arg) {
    const uint32_t waiter_index = *(const uint32_t *)arg;
    const hrt_event_bits_t mask = event_scan_mask(waiter_index);

    for (;;) {
        hrt_event_bits_t matched = 0u;
        if (hrt_event_wait(&g_signal_event, mask,
                           (unsigned)HRT_EVENT_CLEAR_ON_EXIT,
                           &matched) != 0 || matched != mask) {
            example_fail(30u + waiter_index);
        }
        g_signal_wake_count++;
    }
}

static int signal_wake_count_valid(uint32_t samples) {
    const uint32_t expected = expected_wakes_per_sample();
    return g_signal_wake_count == samples * expected;
}

static void sample_controller_task(void *arg) {
    (void)arg;
    uint32_t seen = 0u;

    tim2_init_event(g_timing_event_hz);
    tim2_arm_one_shot();

    for (;;) {
        while (g_timing_stats.count == seen) {
            __asm volatile("nop");
        }
        seen = g_timing_stats.count;

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ALL || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_WAKE
        if (!signal_wake_count_valid(seen)) {
            g_example_error = 40u;
        }
#endif

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ALL
        /* Normalize the next sample even when no waiter consumed bit 0. */
        (void)hrt_event_clear(&g_signal_event, 0x1u);
#endif

        if (g_timing_stats.count >= g_timing_target_samples) {
            timing_finish();
        }
        tim2_arm_one_shot();
    }
}

static void timer_starter_task(void *arg) {
    (void)arg;
    tim2_init_event(g_timing_event_hz);
    tim2_arm_one_shot();
    hrt_task_delete();
}

int main(void) {
    SystemInit();
    hold_cm4();
    dwt_init();
    stats_init(&g_timing_stats);
    stats_init(&g_pendsv_save_stats);
    stats_init(&g_pendsv_restore_stats);
    stats_init(&g_pendsv_software_stats);
    stats_init(&g_pendsv_to_task_stats);
    stats_init(&g_irq_tail_to_pendsv_stats);
    stats_init(&g_hp_irq_stats);
    hrt_sem_init(&g_event_sem, 0);
    hrt_sem_init(&g_handoff_gate, 0);
    hrt_mutex_init(&g_handoff_mutex);
    hrt_event_init(&g_signal_event);

    const hrt_config_t cfg = {
        .tick_hz = 1000,
        .policy = HRT_SCHED_PRIORITY,
        .default_slice = 0,
        .core_hz = SystemCoreClock,
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_YIELD_SWITCH || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SEM_TASK_HANDOFF || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_BASELINE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_IRQ_HP_NESTED
        /* No periodic tick: exclude intentional timer interference from the
           baseline yield-to-peer handoff sample. */
        .tick_src = HRT_TICK_EXTERNAL
#else
        .tick_src = HRT_TICK_SYSTICK
#endif
    };

    if (hrt_init(&cfg) != 0) example_fail(1u);

    const hrt_task_attr_t latency_attr = { .priority = HRT_PRIO0, .timeslice = 0 };
    const hrt_task_attr_t starter_attr = { .priority = HRT_PRIO1, .timeslice = 0 };

#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_SEM_TASK_HANDOFF || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
    g_handoff_high_id = hrt_create_task(handoff_high_task, 0,
                                        g_latency_stack, STACK_WORDS,
                                        &latency_attr);
    if (g_handoff_high_id < 0) example_fail(106u);
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_MUTEX_PI_HANDOFF
    if (hrt_create_task(handoff_low_task, 0, g_starter_stack,
                        STACK_WORDS, &starter_attr) < 0) example_fail(107u);
#else
    if (hrt_create_task(semaphore_handoff_low_task, 0, g_starter_stack,
                        STACK_WORDS, &starter_attr) < 0) example_fail(108u);
#endif
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_YIELD_SWITCH
    if (hrt_create_task(yield_source_task, 0, g_latency_stack,
                        STACK_WORDS, &latency_attr) < 0) example_fail(86u);
    if (hrt_create_task(yield_target_task, 0, g_starter_stack,
                        STACK_WORDS, &latency_attr) < 0) example_fail(87u);
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_NONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ONE || \
    HRT_TIMING_CASE_ID == HRT_TIMING_CASE_EVENT_SCAN_ALL
    for (uint32_t i = 0u; i < HRT_TIMING_SIGNAL_WAITERS; ++i) {
        g_signal_waiter_ids[i] = i;
        if (hrt_create_task(event_scan_waiter_task, &g_signal_waiter_ids[i],
                            g_signal_waiter_stacks[i], SIGNAL_WAITER_STACK_WORDS,
                            &latency_attr) < 0) {
            example_fail(50u + i);
        }
    }
    if (hrt_create_task(sample_controller_task, 0, g_starter_stack,
                        STACK_WORDS, &starter_attr) < 0) {
        example_fail(82u);
    }
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_NO_WAKE
    g_notify_target = hrt_create_task(sample_controller_task, 0, g_starter_stack,
                                      STACK_WORDS, &starter_attr);
    if (g_notify_target < 0) example_fail(83u);
#elif HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_WAKE
    g_notify_target = hrt_create_task(latency_task, 0, g_latency_stack,
                                      STACK_WORDS, &latency_attr);
    if (g_notify_target < 0) example_fail(84u);
    if (hrt_create_task(sample_controller_task, 0, g_starter_stack,
                        STACK_WORDS, &starter_attr) < 0) {
        example_fail(85u);
    }
#else
    const int latency_id = hrt_create_task(latency_task, 0, g_latency_stack,
                                           STACK_WORDS, &latency_attr);
    if (latency_id < 0) example_fail(2u);
#if HRT_TIMING_CASE_ID == HRT_TIMING_CASE_NOTIFY_ISR_TO_TASK
    g_notify_target = latency_id;
#endif
    if (hrt_create_task(timer_starter_task, 0, g_starter_stack,
                        STACK_WORDS, &starter_attr) < 0) {
        example_fail(3u);
    }
#endif

    hrt_start();
    example_fail(4u);
    return 1;
}
