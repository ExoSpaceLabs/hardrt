#include <stddef.h>
#include <stdint.h>

#include "hardrt.h"
#include "stm32h7xx.h"

/* Hardware-only diagnostic of HardRT's existing BASEPRI critical-section
 * contract. These two symbols are intentionally private port entry points. */
extern void hrt_port_crit_enter(void);
extern void hrt_port_crit_exit(void);
extern void SystemInit(void);
extern uint32_t SystemCoreClock;

#ifndef HARDRT_MASKING_SAMPLES
#define HARDRT_MASKING_SAMPLES 10000u
#endif

#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)
#define DWT_CTRL   (*(volatile uint32_t *)0xE0001000u)
#define DEMCR      (*(volatile uint32_t *)0xE000EDFCu)
#define CASE_COUNT 3u
#define STACK_WORDS 512u
#define WORK_ITERATIONS 128u

/* Fixed-layout result consumed at masking_target_reached() by GDB.
 * None of these fields belong to the production kernel's API or ABI. */
typedef struct {
    uint32_t core_hz;             /* +0 */
    uint32_t target_samples;      /* +4 */
    uint32_t error;               /* +8 */
    uint32_t basepri_ceiling;     /* +12 */
    uint32_t low_irq_priority;    /* +16 */
    uint32_t high_irq_priority;   /* +20 */
    uint32_t work_iterations;     /* +24 */
    uint32_t final_basepri;       /* +28 */
    uint32_t irq_count[3];        /* +32/36/40 */
    uint32_t seen_basepri[3];     /* +44/48/52 */
    uint32_t latency_min[3];      /* +56/60/64 */
    uint32_t latency_avg[3];      /* +68/72/76 */
    uint32_t latency_max[3];      /* +80/84/88 */
    uint32_t masked_work_min;     /* +92 */
    uint32_t masked_work_avg;     /* +96 */
    uint32_t masked_work_max;     /* +100 */
} masking_result_t;

_Static_assert(offsetof(masking_result_t, latency_min) == 56u, "masking ABI");
_Static_assert(offsetof(masking_result_t, masked_work_min) == 92u, "masking ABI");
_Static_assert(sizeof(masking_result_t) == 104u, "masking ABI");

typedef struct {
    uint64_t sum;
    uint32_t count;
    uint32_t min;
    uint32_t max;
} stats_t;

static uint32_t g_task_stack[STACK_WORDS] __attribute__((aligned(8)));
static volatile masking_result_t g_result;
static stats_t g_latency[CASE_COUNT];
static stats_t g_mask_work;

static volatile uint32_t g_active_case = CASE_COUNT;
static volatile uint32_t g_irq_entry_cycles;
static volatile uint32_t g_irq_count[CASE_COUNT];
static volatile uint32_t g_seen_mask[CASE_COUNT];
static volatile uint32_t g_work_sink;

static inline void barrier(void) {
    __asm volatile("dsb 0xF" ::: "memory");
    __asm volatile("isb 0xF" ::: "memory");
}
static inline uint32_t cycles_now(void) { return DWT_CYCCNT; }
static inline uint32_t get_basepri(void) {
    uint32_t value;
    __asm volatile("mrs %0, BASEPRI" : "=r"(value));
    return value;
}
static inline uint32_t get_primask(void) {
    uint32_t value;
    __asm volatile("mrs %0, PRIMASK" : "=r"(value));
    return value;
}
static void stats_init(stats_t *s) {
    s->sum = 0u; s->count = 0u; s->min = UINT32_MAX; s->max = 0u;
}
static void stats_add(stats_t *s, uint32_t cycles) {
    if (cycles < s->min) s->min = cycles;
    if (cycles > s->max) s->max = cycles;
    s->sum += cycles;
    s->count++;
}
static uint32_t stats_avg(const stats_t *s) {
    return s->count == 0u ? 0u : (uint32_t)(s->sum / s->count);
}
static void work_payload(void) {
    uint32_t value = g_work_sink;
    for (uint32_t i = 0u; i < WORK_ITERATIONS; ++i) {
        value = (value << 1u) ^ (value >> 7u) ^ i;
        __asm volatile("" : "+r"(value) :: "memory");
    }
    g_work_sink = value;
}

__attribute__((noinline, used))
void masking_target_reached(const volatile masking_result_t *result) {
    __asm volatile("" : : "r"(result) : "memory");
    for (;;) __asm volatile("wfi");
}

static void finish(uint32_t error) {
    /* Preserve an asynchronous IRQ-source/handler mismatch if completion
     * succeeds otherwise; never overwrite a hardware error with zero. */
    if (error != 0u) g_result.error = error;
    g_result.core_hz = SystemCoreClock;
    g_result.target_samples = HARDRT_MASKING_SAMPLES;
    g_result.work_iterations = WORK_ITERATIONS;
    g_result.final_basepri = get_basepri();
    for (uint32_t c = 0u; c < CASE_COUNT; ++c) {
        g_result.irq_count[c] = g_irq_count[c];
        g_result.seen_basepri[c] = g_seen_mask[c];
        g_result.latency_min[c] = g_latency[c].count ? g_latency[c].min : 0u;
        g_result.latency_avg[c] = stats_avg(&g_latency[c]);
        g_result.latency_max[c] = g_latency[c].max;
        if (error == 0u && g_latency[c].count != HARDRT_MASKING_SAMPLES)
            g_result.error = 40u + c;
    }
    g_result.masked_work_min = g_mask_work.count ? g_mask_work.min : 0u;
    g_result.masked_work_avg = stats_avg(&g_mask_work);
    g_result.masked_work_max = g_mask_work.max;
    if (error == 0u && g_mask_work.count != HARDRT_MASKING_SAMPLES)
        g_result.error = 44u;
    if (g_result.final_basepri != 0u || get_primask() != 0u)
        g_result.error = 45u;
    masking_target_reached(&g_result);
}
static void fail(uint32_t code) { finish(code); }

static void record_irq(uint32_t irq_kind) {
    /* First C-level timestamp: includes vector entry/prologue overhead. */
    const uint32_t entry = cycles_now();
    const uint32_t kind = g_active_case;
    if (kind >= CASE_COUNT || (kind == 2u) != (irq_kind == 2u)) {
        g_result.error = 50u;
        return;
    }
    g_irq_entry_cycles = entry;
    g_seen_mask[kind] = get_basepri();
    g_irq_count[kind]++;
}
void TIM2_IRQHandler(void) { record_irq(2u); }
void TIM3_IRQHandler(void) { record_irq(1u); }

static inline void hold_cm4(void) {
#define RCC_BASE_NEW   0x58024400UL
#define RCC_GCR        (*(volatile uint32_t *)(RCC_BASE_NEW + 0x0u))
#define RCC_GRSTCSETR  (*(volatile uint32_t *)(RCC_BASE_NEW + 0x8u))
    RCC_GCR &= ~(1u << 0);
    RCC_GRSTCSETR = 1u;
}

static void configure_irq(void) {
#ifndef __NVIC_PRIO_BITS
#error "CMSIS __NVIC_PRIO_BITS is required for BASEPRI timing"
#endif
    hrt_port_crit_enter();
    const uint32_t mask = get_basepri();
    hrt_port_crit_exit();
    if (mask == 0u || get_basepri() != 0u) fail(10u);

    const uint32_t shift = 8u - (uint32_t)__NVIC_PRIO_BITS;
    const uint32_t ceiling = mask >> shift;
    const uint32_t maximum = (1u << (uint32_t)__NVIC_PRIO_BITS) - 1u;
    if (ceiling < 1u || ceiling >= maximum) fail(11u);
    g_result.basepri_ceiling = mask;
    g_result.low_irq_priority = ceiling + 1u;
    g_result.high_irq_priority = ceiling - 1u;

    /* TIM2 and TIM3 are software-pended NVIC sources: no timer clock or
     * periodic peripheral event is enabled for these diagnostic images. */
    NVIC_SetPriority(TIM2_IRQn, ceiling - 1u);
    NVIC_SetPriority(TIM3_IRQn, ceiling + 1u);
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM2_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
}

static void run_one(uint32_t kind) {
    const IRQn_Type irq = kind == 2u ? TIM2_IRQn : TIM3_IRQn;
    const uint32_t before = g_irq_count[kind];
    const uint32_t expected_mask = kind == 2u ? g_result.basepri_ceiling : 0u;
    g_active_case = kind;
    NVIC_ClearPendingIRQ(irq);
    barrier();
    if (g_result.error != 0u || get_basepri() != 0u || get_primask() != 0u)
        fail(12u);

    if (kind != 0u) {
        hrt_port_crit_enter();
        if (get_basepri() != g_result.basepri_ceiling) fail(13u);
    }
    const uint32_t start = cycles_now();
    NVIC_SetPendingIRQ(irq);
    barrier();

    if (kind == 1u) {
        /* IRQ at ceiling+1 must remain pending throughout the bounded
         * synthetic critical work; no ISR may execute while BASEPRI blocks it. */
        if (g_irq_count[kind] != before) fail(20u);
        const uint32_t work_start = cycles_now();
        work_payload();
        stats_add(&g_mask_work, cycles_now() - work_start);
        if (g_irq_count[kind] != before) fail(21u);
        hrt_port_crit_exit();
        barrier();
    } else if (kind == 2u) {
        /* IRQ at ceiling-1 must execute even while BASEPRI remains active. */
        if (g_irq_count[kind] != before + 1u) fail(22u);
        if (g_seen_mask[kind] != g_result.basepri_ceiling) fail(23u);
        work_payload();
        hrt_port_crit_exit();
        barrier();
    } else {
        /* Same CPU work as the masked case, but after unmasked IRQ entry. */
        if (g_irq_count[kind] != before + 1u) fail(24u);
        work_payload();
    }

    if (g_result.error != 0u ||
        g_irq_count[kind] != before + 1u ||
        g_seen_mask[kind] != expected_mask ||
        get_basepri() != 0u || get_primask() != 0u) fail(25u);
    const uint32_t elapsed = g_irq_entry_cycles - start;
    if (elapsed == 0u || elapsed > 2000000u) fail(26u);
    stats_add(&g_latency[kind], elapsed);
}

static void timing_task(void *arg) {
    (void)arg;
    configure_irq();
    for (uint32_t n = 0u; n < HARDRT_MASKING_SAMPLES; ++n) {
        run_one(0u);  /* low-priority IRQ unmasked */
        run_one(1u);  /* low-priority IRQ masked during fixed critical work */
        run_one(2u);  /* high-priority IRQ while BASEPRI active */
    }
    NVIC_DisableIRQ(TIM2_IRQn);
    NVIC_DisableIRQ(TIM3_IRQn);
    finish(0u);
}

int main(void) {
    SystemInit();
    hold_cm4();
    DEMCR |= (1u << 24);
    DWT_CYCCNT = 0u;
    DWT_CTRL |= 1u;
    for (uint32_t i = 0u; i < CASE_COUNT; ++i) stats_init(&g_latency[i]);
    stats_init(&g_mask_work);

    const hrt_config_t config = {
        .tick_hz = 1000u,
        .policy = HRT_SCHED_PRIORITY,
        .default_slice = 0u,
        .core_hz = SystemCoreClock,
        .tick_src = HRT_TICK_EXTERNAL
    };
    if (hrt_init(&config) != 0) fail(1u);
    const hrt_task_attr_t attr = { .priority = HRT_PRIO0, .timeslice = 0u };
    if (hrt_create_task(timing_task, 0, g_task_stack,
                        STACK_WORDS, &attr) < 0) fail(2u);
    hrt_start();
    fail(3u);
    return 1;
}
