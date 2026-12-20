/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <string.h>

#include "hardrt.h"
#include "hardrt_port.h"
#include "hardrt_cfg.h"
#include "hardrt_time.h"
#include "hardrt_port_int.h"
#include "hardrt_deadline.h"
#include "hardrt_timing.h"

#ifndef HARDRT_STALL_ON_ERROR
#define HARDRT_STALL_ON_ERROR 0
#endif

#ifndef HARDRT_DEBUG
#define HARDRT_DEBUG 0
#endif

/* Globals */
static _hrt_tcb_t g_tcbs[HARDRT_MAX_TASKS];
static int g_current = -1;
static uint32_t g_tick = 0;
static uint32_t g_tick_hz = 1000;
static hrt_policy_t g_policy = HRT_SCHED_PRIORITY_RR;
static uint16_t g_default_slice = 5;
static uint32_t g_core_hz = 0;
static hrt_tick_source_t g_tick_src = HRT_TICK_SYSTICK;
static uint8_t g_explicit_yield = 0u;
static uint32_t g_ready_prio_mask = 0u;
volatile hrt_err g_error = NONE;

#ifdef HARDRT_TEST_HOOKS
static uint32_t g_test_wake_preempt_decisions = 0u;
#endif

#if HARDRT_DEBUG == 1
volatile int dbg_pick;
volatile int dbg_id_save;
volatile uint32_t dbg_sp_save;
volatile int dbg_id_load;
volatile uint32_t dbg_sp_load;
volatile int dbg_ct_id;
volatile uint32_t dbg_ct_sp;
volatile uint32_t dbg_tsk_q = 0;
volatile uint32_t dbg_make_ready_id;
volatile uint32_t dbg_make_ready_state;
volatile uint32_t dbg_pend_from_core;
#endif

/*
 * Ready tasks use one intrusive next-ID array with a policy-selected queue
 * representation:
 *
 * - PRIORITY / PRIORITY_RR: one FIFO per priority plus a non-empty bitmap;
 * - RR: one global FIFO that ignores task priority entirely.
 *
 * READY membership is encoded directly in g_rq_next[]: HRT_RQ_NONE means the
 * task is not queued; a queued task always has a non-NONE link. The queue tail
 * self-links so membership remains O(1) without a separate TCB flag or side
 * array. Traversal is count-bounded, therefore the tail self-link is never
 * followed beyond the logical end of the queue.
 */
#define HRT_RQ_NONE UINT8_MAX

typedef struct {
    uint8_t head;
    uint8_t tail;
    uint8_t count;
} ready_q_t;

static ready_q_t g_rq[HARDRT_MAX_PRIO];
static ready_q_t g_rrq;
static uint8_t g_rq_next[HARDRT_MAX_TASKS];

/*
 * Sleeping tasks use one global intrusive delta queue. g_sleep_delta[id] is
 * relative to the preceding node, so the tick path only touches the head when
 * nothing expires. Equal deadlines are represented by zero-delta followers.
 * Insertion is bounded O(N) in task context; cancellation is O(1) using
 * per-task predecessor links. Tick queue traversal is O(1) without expiry
 * and O(K) for K expired queue nodes (cancellation callbacks may add work).
 */
#define HRT_SLEEP_NONE UINT8_MAX

typedef enum {
    HRT_TIMER_NONE = 0,
    HRT_TIMER_SLEEP,
    HRT_TIMER_WAIT
} hrt_timer_kind_t;

static uint8_t g_sleep_head = HRT_SLEEP_NONE;
static uint8_t g_sleep_next[HARDRT_MAX_TASKS];
/* Private predecessor links make arbitrary task timeout cancellation O(1)
 * without changing insertion order, delta accounting or installed ABI. */
static uint8_t g_sleep_prev[HARDRT_MAX_TASKS];
static uint32_t g_sleep_delta[HARDRT_MAX_TASKS];
static uint8_t g_timer_kind[HARDRT_MAX_TASKS];
static hrt_wait_result_t g_wait_result[HARDRT_MAX_TASKS];
static hrt_wait_cancel_fn_t g_wait_cancel[HARDRT_MAX_TASKS];
static void *g_wait_context[HARDRT_MAX_TASKS];

_hrt_tcb_t *hrt__tcb(const int id) {
#if HARDRT_DEBUG == 1
    if (id < 0 || id >= HARDRT_MAX_TASKS) return NULL;
#endif
    return &g_tcbs[id];
}

void hrt__init_idle_task(void);
void hrt_port_enter_scheduler(void);
void hrt_port_yield_to_scheduler(void);

/* ------------- Queue helpers ------------- */
static void readyq_reset_storage(void) {
    memset(g_rq, 0, sizeof(g_rq));
    memset(&g_rrq, 0, sizeof(g_rrq));
    memset(g_rq_next, HRT_RQ_NONE, sizeof(g_rq_next));
    g_ready_prio_mask = 0u;

    g_rrq.head = HRT_RQ_NONE;
    g_rrq.tail = HRT_RQ_NONE;
    for (int p = 0; p < HARDRT_MAX_PRIO; ++p) {
        g_rq[p].head = HRT_RQ_NONE;
        g_rq[p].tail = HRT_RQ_NONE;
    }
}

static inline int ready_is_queued(const int id) {
    return g_rq_next[id] != HRT_RQ_NONE;
}

static uint8_t rq_first_ready_priority(const uint32_t mask) {
#if defined(__GNUC__) || defined(__clang__)
    return (uint8_t)__builtin_ctz(mask);
#else
    uint32_t value = mask;
    uint8_t p = 0u;
    if ((value & 0x0000FFFFu) == 0u) { value >>= 16u; p = (uint8_t)(p + 16u); }
    if ((value & 0x000000FFu) == 0u) { value >>= 8u; p = (uint8_t)(p + 8u); }
    if ((value & 0x0000000Fu) == 0u) { value >>= 4u; p = (uint8_t)(p + 4u); }
    if ((value & 0x00000003u) == 0u) { value >>= 2u; p = (uint8_t)(p + 2u); }
    if ((value & 0x00000001u) == 0u) p = (uint8_t)(p + 1u);
    return p;
#endif
}

static inline int readyq_can_push(const ready_q_t *q, const int id) {
    if (ready_is_queued(id)) {
#if HARDRT_DEBUG == 1
        dbg_tsk_q = (uint32_t)id;
#endif
        hrt_error(ERR_DUP_READY);
        return 0;
    }
    if (q->count >= HARDRT_MAX_TASKS) {
#if HARDRT_DEBUG == 1
        dbg_tsk_q = q->count;
#endif
        hrt_error(ERR_RQ_OVERFLOW);
        return 0;
    }
    return 1;
}

static inline void readyq_push_tail_unchecked(ready_q_t *q, const int id) {
    const uint8_t task_id = (uint8_t)id;

    /* A queued tail self-links. This makes g_rq_next[id] != HRT_RQ_NONE an
       authoritative O(1) membership test without an extra hot-path write. */
    g_rq_next[task_id] = task_id;
    if (q->count == 0u) {
        q->head = task_id;
    } else {
        g_rq_next[q->tail] = task_id;
    }
    q->tail = task_id;
    q->count++;
#if HARDRT_DEBUG == 1
    dbg_tsk_q = q->count;
#endif
}

static inline void readyq_push_front_unchecked(ready_q_t *q, const int id) {
    const uint8_t task_id = (uint8_t)id;

    if (q->count == 0u) {
        q->head = task_id;
        q->tail = task_id;
        g_rq_next[task_id] = task_id;
    } else {
        g_rq_next[task_id] = q->head;
        q->head = task_id;
    }
    q->count++;
#if HARDRT_DEBUG == 1
    dbg_tsk_q = q->count;
#endif
}

static int readyq_pop(ready_q_t *q) {
    if (q->count == 0u) return -1;

    const uint8_t task_id = q->head;
#if HARDRT_DEBUG == 1
    if (task_id == HRT_RQ_NONE || task_id >= HARDRT_MAX_TASKS) {
        dbg_tsk_q = (uint32_t)-2000;
        hrt_error(ERR_INVALID_ID_FROM_RQ);
        return -1;
    }
#endif

    const uint8_t next = g_rq_next[task_id];
    q->count--;
    if (q->count == 0u) {
        q->head = HRT_RQ_NONE;
        q->tail = HRT_RQ_NONE;
    } else {
        q->head = next;
    }
    g_rq_next[task_id] = HRT_RQ_NONE;
#if HARDRT_DEBUG == 1
    dbg_tsk_q = q->count;
#endif
    return (int)task_id;
}

/* Bounded removal from priority READY FIFO with self-linked tail. */
static int readyq_remove(ready_q_t *q, int id) {
    uint8_t prev = HRT_RQ_NONE;
    uint8_t cur = q->head;
    for (uint8_t n = 0u; n < q->count; ++n) {
        if (cur == HRT_RQ_NONE || cur >= HARDRT_MAX_TASKS) return -1;
        if (cur == (uint8_t)id) {
            uint8_t next = g_rq_next[cur];
            q->count--;
            if (q->count == 0u) {
                q->head = HRT_RQ_NONE;
                q->tail = HRT_RQ_NONE;
            } else if (prev == HRT_RQ_NONE) {
                q->head = next;
            } else if (cur == q->tail) {
                q->tail = prev;
                g_rq_next[prev] = prev;
            } else {
                g_rq_next[prev] = next;
            }
            g_rq_next[cur] = HRT_RQ_NONE;
            return 0;
        }
        prev = cur;
        cur = g_rq_next[cur];
    }
    return -1;
}

static inline void ready_push_tail_known_unqueued(const int id) {
    const _hrt_tcb_t *t = &g_tcbs[id];
    if (g_policy == HRT_SCHED_RR) {
        readyq_push_tail_unchecked(&g_rrq, id);
        return;
    }

    if (t->prio >= HARDRT_MAX_PRIO) {
        hrt_error(ERR_INVALID_PRIO);
        return;
    }
    readyq_push_tail_unchecked(&g_rq[t->prio], id);
    g_ready_prio_mask |= (uint32_t)(1u << t->prio);
}

static inline void ready_push_front_known_unqueued(const int id) {
    const _hrt_tcb_t *t = &g_tcbs[id];
    if (g_policy == HRT_SCHED_RR) {
        readyq_push_front_unchecked(&g_rrq, id);
        return;
    }

    if (t->prio >= HARDRT_MAX_PRIO) {
        hrt_error(ERR_INVALID_PRIO);
        return;
    }
    readyq_push_front_unchecked(&g_rq[t->prio], id);
    g_ready_prio_mask |= (uint32_t)(1u << t->prio);
}

static int ready_push_tail(const int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return 0;
    }
    const _hrt_tcb_t *t = &g_tcbs[id];
    ready_q_t *q = &g_rrq;

    if (g_policy != HRT_SCHED_RR) {
        if (t->prio >= HARDRT_MAX_PRIO) {
            hrt_error(ERR_INVALID_PRIO);
            return 0;
        }
        q = &g_rq[t->prio];
    }
    if (!readyq_can_push(q, id)) return 0;

    readyq_push_tail_unchecked(q, id);
    if (g_policy != HRT_SCHED_RR) {
        g_ready_prio_mask |= (uint32_t)(1u << t->prio);
    }
    return 1;
}

static int ready_push_front(const int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return 0;
    }
    const _hrt_tcb_t *t = &g_tcbs[id];
    ready_q_t *q = &g_rrq;

    if (g_policy != HRT_SCHED_RR) {
        if (t->prio >= HARDRT_MAX_PRIO) {
            hrt_error(ERR_INVALID_PRIO);
            return 0;
        }
        q = &g_rq[t->prio];
    }
    if (!readyq_can_push(q, id)) return 0;

    readyq_push_front_unchecked(q, id);
    if (g_policy != HRT_SCHED_RR) {
        g_ready_prio_mask |= (uint32_t)(1u << t->prio);
    }
    return 1;
}

static int ready_pop(void) {
    if (g_policy == HRT_SCHED_RR) return readyq_pop(&g_rrq);
    if (g_ready_prio_mask == 0u) return -1;

    const uint8_t p = rq_first_ready_priority(g_ready_prio_mask);
    const int id = readyq_pop(&g_rq[p]);
    if (g_rq[p].count == 0u) g_ready_prio_mask &= ~(uint32_t)(1u << p);
    return id;
}

static uint8_t ready_snapshot(uint8_t order[HARDRT_MAX_TASKS]) {
    uint8_t count = 0u;

    if (g_policy == HRT_SCHED_RR) {
        uint8_t current = g_rrq.head;
        for (uint8_t n = 0u; n < g_rrq.count; ++n) {
            if (current == HRT_RQ_NONE || current >= HARDRT_MAX_TASKS) break;
            order[count++] = current;
            current = g_rq_next[current];
        }
        return count;
    }

    for (uint8_t p = 0u; p < HARDRT_MAX_PRIO; ++p) {
        uint8_t current = g_rq[p].head;
        for (uint8_t n = 0u; n < g_rq[p].count; ++n) {
            if (current == HRT_RQ_NONE || current >= HARDRT_MAX_TASKS) break;
            order[count++] = current;
            current = g_rq_next[current];
        }
    }
    return count;
}

static void sleepq_insert(const int id, const uint32_t ticks) {
    const uint8_t task_id = (uint8_t)id;
    uint8_t prev = HRT_SLEEP_NONE;
    uint8_t current = g_sleep_head;
    uint32_t remaining = ticks;

    /* Advance while the new deadline is at or after the current node. For an
     * equal deadline, walk past any zero-delta followers so equal-time wakes
     * retain insertion order. */
    while (current != HRT_SLEEP_NONE && remaining >= g_sleep_delta[current]) {
        remaining -= g_sleep_delta[current];
        prev = current;
        current = g_sleep_next[current];
        if (remaining == 0u) {
            while (current != HRT_SLEEP_NONE && g_sleep_delta[current] == 0u) {
                prev = current;
                current = g_sleep_next[current];
            }
            break;
        }
    }

    g_sleep_delta[task_id] = remaining;
    g_sleep_next[task_id] = current;
    g_sleep_prev[task_id] = prev;
    if (current != HRT_SLEEP_NONE) {
        g_sleep_delta[current] -= remaining;
        g_sleep_prev[current] = task_id;
    }

    if (prev == HRT_SLEEP_NONE) {
        g_sleep_head = task_id;
    } else {
        g_sleep_next[prev] = task_id;
    }
}

static int sleepq_remove(const int id) {
    if (id < 0 || id >= HARDRT_APP_MAX_TASKS) return -1;

    const uint8_t task_id = (uint8_t)id;
    const uint8_t prev = g_sleep_prev[task_id];
    const uint8_t next = g_sleep_next[task_id];

    /* Fail closed on missing/corrupt membership. There is deliberately no
     * linear search here: only the target and its two neighbor links matter.
     * This routine is called under the same kernel critical section as insert
     * and tick-pop, so these checks and updates are serialized. */
    if (g_timer_kind[task_id] == (uint8_t)HRT_TIMER_NONE ||
        (prev == HRT_SLEEP_NONE
             ? g_sleep_head != task_id
             : prev >= HARDRT_APP_MAX_TASKS ||
               g_sleep_next[prev] != task_id) ||
        (next != HRT_SLEEP_NONE &&
         (next >= HARDRT_APP_MAX_TASKS ||
          g_sleep_prev[next] != task_id))) {
        return -1;
    }

    if (next != HRT_SLEEP_NONE) {
        /* Preserve the successor's absolute deadline when bypassing a node. */
        g_sleep_delta[next] += g_sleep_delta[task_id];
        g_sleep_prev[next] = prev;
    }

    if (prev == HRT_SLEEP_NONE) {
        g_sleep_head = next;
    } else {
        g_sleep_next[prev] = next;
    }

    g_sleep_prev[task_id] = HRT_SLEEP_NONE;
    g_sleep_next[task_id] = HRT_SLEEP_NONE;
    g_sleep_delta[task_id] = 0u;
    return 0;
}

static void timer_clear_locked(const int id) {
    g_timer_kind[id] = (uint8_t)HRT_TIMER_NONE;
    g_wait_cancel[id] = NULL;
    g_wait_context[id] = NULL;
}

int hrt__wait_timeout_arm_locked(const int task_id,
                                 const hrt_tick_t distance,
                                 const hrt_wait_cancel_fn_t cancel_fn,
                                 void *context) {
    if (task_id < 0 || task_id >= HARDRT_APP_MAX_TASKS ||
        distance == 0u || distance >= HRT_TICK_HALF_RANGE ||
        cancel_fn == NULL ||
        g_timer_kind[task_id] != (uint8_t)HRT_TIMER_NONE) {
        hrt_error(ERR_INVALID_STATE);
        return -1;
    }

    g_wait_result[task_id] = HRT_WAIT_ERROR;
    g_wait_cancel[task_id] = cancel_fn;
    g_wait_context[task_id] = context;
    g_timer_kind[task_id] = (uint8_t)HRT_TIMER_WAIT;
    sleepq_insert(task_id, distance);
    return 0;
}

void hrt__wait_satisfied_locked(const int task_id) {
    if (task_id < 0 || task_id >= HARDRT_APP_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return;
    }

    if (g_timer_kind[task_id] == (uint8_t)HRT_TIMER_WAIT) {
        if (sleepq_remove(task_id) != 0) {
            hrt_error(ERR_INVALID_STATE);
        }
        timer_clear_locked(task_id);
    } else if (g_timer_kind[task_id] == (uint8_t)HRT_TIMER_SLEEP) {
        hrt_error(ERR_INVALID_STATE);
        return;
    }

    g_wait_result[task_id] = HRT_WAIT_OK;
}

hrt_wait_result_t hrt__wait_result_take_locked(const int task_id) {
    if (task_id < 0 || task_id >= HARDRT_APP_MAX_TASKS) {
        return HRT_WAIT_ERROR;
    }

    const hrt_wait_result_t result = g_wait_result[task_id];
    g_wait_result[task_id] = HRT_WAIT_ERROR;
    return result;
}

static int stack_bounds(const uint32_t *base, const size_t words,
                        uintptr_t *lo, uintptr_t *hi) {
    if (base == NULL || lo == NULL || hi == NULL) return 0;
    if (words > (size_t)(UINTPTR_MAX / sizeof(uint32_t))) return 0;

    const uintptr_t start = (uintptr_t)base;
    const uintptr_t bytes = (uintptr_t)(words * sizeof(uint32_t));
    if (start > UINTPTR_MAX - bytes) return 0;

    *lo = start;
    *hi = start + bytes;
    return 1;
}

static int stack_overlaps(const uintptr_t a_lo, const uintptr_t a_hi,
                          const uintptr_t b_lo, const uintptr_t b_hi) {
    return a_lo < b_hi && b_lo < a_hi;
}

/* Helper to fetch/store SP for a given task id. */
uint32_t *_get_sp(const int id) {
    return hrt__tcb(id)->sp;
}

void _set_sp(const int id, uint32_t *sp) {
    if (sp == NULL) hrt_error(ERR_SP_NULL);
    hrt__tcb(id)->sp = sp;
}

/* ------------- Core API ------------- */
int hrt_init(const hrt_config_t *cfg) {
    memset(g_tcbs, 0, sizeof(g_tcbs));
    readyq_reset_storage();
    memset(g_sleep_next, HRT_SLEEP_NONE, sizeof(g_sleep_next));
    memset(g_sleep_prev, HRT_SLEEP_NONE, sizeof(g_sleep_prev));
    memset(g_sleep_delta, 0, sizeof(g_sleep_delta));
    memset(g_timer_kind, HRT_TIMER_NONE, sizeof(g_timer_kind));
    memset(g_wait_cancel, 0, sizeof(g_wait_cancel));
    memset(g_wait_context, 0, sizeof(g_wait_context));
    for (int i = 0; i < HARDRT_MAX_TASKS; ++i) {
        g_tcbs[i].slot_state = HRT_SLOT_UNUSED;
        g_wait_result[i] = HRT_WAIT_ERROR;
    }

    g_tick = 0;
    g_current = -1;
    g_explicit_yield = 0u;
    g_sleep_head = HRT_SLEEP_NONE;

    if (cfg) {
        g_tick_hz = cfg->tick_hz ? cfg->tick_hz : 1000;
        g_policy = cfg->policy;
        g_default_slice = cfg->default_slice;
        g_core_hz = cfg->core_hz;
        g_tick_src = cfg->tick_src;
    } else {
        g_tick_hz = 1000;
        g_policy = HRT_SCHED_PRIORITY_RR;
        g_default_slice = 5;
        g_core_hz = 0;
        g_tick_src = HRT_TICK_SYSTICK;
    }

    /* Finish all kernel-owned state before a port is allowed to touch its tick
       mechanism. Tick configuration itself remains inactive until hrt_start(). */
    g_tcbs[HRT_IDLE_ID].slot_state = HRT_SLOT_USED;
    hrt__init_idle_task();
    if (hrt_port_configure_tick(g_tick_hz) != 0) return -1;
    return 0;
}

int hrt_create_task(hrt_task_fn fn, void *arg,
                    uint32_t *stack_words, size_t n_words,
                    const hrt_task_attr_t *attr) {
    if (!fn || !stack_words || n_words < 64u) {
        hrt_error(ERR_INVALID_TASK);
        return -1;
    }

    uintptr_t new_stack_lo = 0u;
    uintptr_t new_stack_hi = 0u;
    if (!stack_bounds(stack_words, n_words, &new_stack_lo, &new_stack_hi)) {
        hrt_error(ERR_STACK_RANGE);
        return -1;
    }

    /* Preserve the historical default priority when it exists, but keep
       attr==NULL valid for the supported one-priority configuration. */
    const int priority = attr ? (int)attr->priority
                              : ((HARDRT_MAX_PRIO > 1) ? (int)HRT_PRIO1
                                                       : (int)HRT_PRIO0);
    if (priority < 0 || priority >= HARDRT_MAX_PRIO) {
        hrt_error(ERR_INVALID_PRIO);
        return -1;
    }
    const uint16_t timeslice = (uint16_t)(attr ? attr->timeslice : g_default_slice);

    int same_stack_exited = -1;
    int any_exited = -1;

    /*
     * A stack is execution storage, not task identity. Reusing any part of a
     * live task's stack would corrupt both contexts, so reject overlap at the
     * kernel boundary. EXITED tasks no longer execute and are therefore safe
     * to reclaim; prefer reclaiming the exited owner of the same exact stack.
     */
    for (int i = 0; i < HARDRT_APP_MAX_TASKS; ++i) {
        const _hrt_tcb_t *existing = &g_tcbs[i];
        if (existing->slot_state != HRT_SLOT_USED) continue;

        if (existing->state == HRT_EXITED) {
            if (any_exited < 0) any_exited = i;
            if (existing->stack_base == stack_words &&
                existing->stack_words == n_words) {
                same_stack_exited = i;
            }
            continue;
        }

        uintptr_t existing_lo = 0u;
        uintptr_t existing_hi = 0u;
        if (!stack_bounds(existing->stack_base, existing->stack_words,
                          &existing_lo, &existing_hi)) {
            hrt_error(ERR_STACK_RANGE);
            return -1;
        }
        if (stack_overlaps(new_stack_lo, new_stack_hi, existing_lo, existing_hi)) {
            hrt_error(ERR_STACK_IN_USE);
            return -1;
        }
    }

    int id = same_stack_exited;
    if (id < 0) {
        /* Prefer a genuinely free slot; EXITED tasks continue to occupy their
         * slots until capacity requires reclamation. */
        for (int i = 0; i < HARDRT_APP_MAX_TASKS; ++i) {
            if (g_tcbs[i].slot_state == HRT_SLOT_UNUSED) {
                id = i;
                break;
            }
        }
    }
    if (id < 0) id = any_exited;
    if (id < 0) {
        hrt_error(ERR_NO_TASKS);
        return -1;
    }

    _hrt_tcb_t *t = hrt__tcb(id);
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        return -1;
    }

    /* Keep the slot non-runnable until every fallible creation step succeeds. */
    memset(t, 0, sizeof(*t));
    t->slot_state = HRT_SLOT_UNUSED;
    t->entry = fn;
    t->arg = arg;
    t->prio = (uint8_t)priority;
    t->base_prio = (uint8_t)priority;
    t->timeslice_cfg = timeslice;
    t->stack_base = stack_words;
    t->stack_words = n_words;

    if (hrt_port_prepare_task_stack(id, hrt__task_trampoline,
                                    stack_words, n_words) != 0) {
        memset(t, 0, sizeof(*t));
        t->slot_state = HRT_SLOT_UNUSED;
        return -1;
    }
#if HARDRT_DEBUG == 1
    dbg_ct_id = id;
    dbg_ct_sp = (uintptr_t)t->sp;
#endif

    t->slot_state = HRT_SLOT_USED;
    t->state = HRT_READY;
    t->slice_left = t->timeslice_cfg;
    if (!ready_push_tail(id)) {
        memset(t, 0, sizeof(*t));
        t->slot_state = HRT_SLOT_UNUSED;
        return -1;
    }
    return id;
}

void hrt_start(void) {
    /* The port owns the atomic scheduler-start boundary, including first
       dispatch and activation of a configured periodic tick. */
    hrt_port_enter_scheduler();
}

static inline uint32_t hrt__ms_to_ticks(const uint32_t ms, const uint32_t tick_hz) {
    if (tick_hz == 0u) return 1u;
    uint64_t t = (uint64_t)ms * (uint64_t)tick_hz + 999ULL;
    t /= 1000ULL;
    if (t == 0u) t = 1u;
    if (t > UINT32_MAX) t = UINT32_MAX;
    return (uint32_t)t;
}

void hrt_sleep(const uint32_t ms) {
    /* v0.5 contract: zero is a pure scheduling point. It must not publish
     * SLEEP state, enter the delta queue, or wait for a tick. */
    if (ms == 0u) {
        hrt_yield();
        return;
    }

#if HARDRT_DEBUG == 1
    if (g_current < 0) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
#endif
    _hrt_tcb_t *t = hrt__tcb(g_current);
#if HARDRT_DEBUG == 1
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        return;
    }
#endif

    const uint32_t ticks = hrt__ms_to_ticks(ms, g_tick_hz);

    /* Publish SLEEP state, delta-queue membership, and the reschedule request
     * atomically with respect to the tick source. This prevents a one-tick
     * sleeper from being woken/requeued while it is still the running task. */
    hrt_port_crit_enter();
    t->wake_tick = g_tick + ticks;
    t->state = HRT_SLEEP;
    g_timer_kind[g_current] = (uint8_t)HRT_TIMER_SLEEP;
    sleepq_insert(g_current, ticks);
#if HARDRT_DEBUG == 1
    dbg_pend_from_core++;
#endif
    hrt__pend_context_switch();
    hrt_port_crit_exit();
    hrt_port_yield_to_scheduler();
}

hrt_delay_result_t hrt_delay_until(const hrt_tick_t deadline,
                                   hrt_tick_t *lateness_ticks) {
    if (lateness_ticks != NULL) *lateness_ticks = 0u;

#if HARDRT_DEBUG == 1
    if (g_current < 0) {
        hrt_error(ERR_INVALID_ID);
        return HRT_DELAY_INVALID_CONTEXT;
    }
#endif

    const int current = g_current;
    _hrt_tcb_t *t = hrt__tcb(current);
#if HARDRT_DEBUG == 1
    if (t == NULL || t->state != HRT_RUNNING) {
        hrt_error(ERR_INVALID_TASK);
        return HRT_DELAY_INVALID_CONTEXT;
    }
#endif

    hrt_tick_t distance = 0u;

    /*
     * Decide and publish the sleep atomically with respect to the tick source.
     * No per-task deadline scan is added to the tick path: future deadlines
     * reuse the existing intrusive delta sleeper queue.
     */
    hrt_port_crit_enter();
    hrt_deadline_relation_t relation =
        hrt__deadline_relation(g_tick, deadline, &distance);

    if (relation == HRT_DEADLINE_AMBIGUOUS) {
        hrt_port_crit_exit();
        return HRT_DELAY_INVALID_DEADLINE;
    }
    if (relation == HRT_DEADLINE_AT) {
        hrt_port_crit_exit();
        return HRT_DELAY_OK;
    }
    if (relation == HRT_DEADLINE_PAST) {
        if (lateness_ticks != NULL) *lateness_ticks = distance;
        hrt_port_crit_exit();
        return HRT_DELAY_MISSED;
    }

    t->wake_tick = deadline;
    t->state = HRT_SLEEP;
    g_timer_kind[current] = (uint8_t)HRT_TIMER_SLEEP;
    sleepq_insert(current, distance);
#if HARDRT_DEBUG == 1
    dbg_pend_from_core++;
#endif
    hrt__pend_context_switch();
    hrt_port_crit_exit();
    hrt_port_yield_to_scheduler();

    /*
     * Expiry becoming READY on time is not enough: higher-priority work or IRQ
     * interference may postpone actual continuation. Check again only when this
     * task runs, making tardiness observable without adding tick-side scanning.
     */
    hrt_port_crit_enter();
    relation = hrt__deadline_relation(g_tick, deadline, &distance);
    if (relation == HRT_DEADLINE_AT) {
        hrt_port_crit_exit();
        return HRT_DELAY_OK;
    }
    if (relation == HRT_DEADLINE_PAST) {
        if (lateness_ticks != NULL) *lateness_ticks = distance;
        hrt_port_crit_exit();
        return HRT_DELAY_MISSED;
    }
    hrt_port_crit_exit();

    /* Resuming before the absolute deadline violates the sleeper contract; an
     * exact half-range separation is outside the supported comparison domain. */
    hrt_error(ERR_INVALID_STATE);
    return HRT_DELAY_INVALID_DEADLINE;
}

void hrt_yield(void) {
#if HARDRT_DEBUG == 1
    if (g_current < 0) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
#endif
    _hrt_tcb_t *t = hrt__tcb(g_current);
#if HARDRT_DEBUG == 1
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        return;
    }
#endif
    if (t->state == HRT_RUNNING) g_explicit_yield = 1u;
#if HARDRT_DEBUG == 1
    dbg_pend_from_core++;
#endif
    hrt__pend_context_switch();
    hrt_port_yield_to_scheduler();
}

void hrt_task_delete(void) {
    const int cur = hrt__get_current();
    if (cur < 0 || cur == HRT_IDLE_ID) return;

    hrt_port_crit_enter();
    _hrt_tcb_t *t = hrt__tcb(cur);
#if HARDRT_DEBUG == 1
    if (t == NULL || t->state != HRT_RUNNING) {
        hrt_port_crit_exit();
        hrt_error(ERR_INVALID_TASK);
        return;
    }
#endif
    t->state = HRT_EXITED;
    hrt_port_crit_exit();

    hrt__pend_context_switch();
    hrt_port_yield_to_scheduler();
}

uint32_t hrt_tick_now(void) { return g_tick; }

uint32_t hrt_now_ms(void) {
    if (g_tick_hz == 0u) return 0u;
    return (uint32_t)(((uint64_t)g_tick * 1000ULL) / (uint64_t)g_tick_hz);
}

void hrt_set_policy(const hrt_policy_t p) {
    if (p == g_policy) return;
    if (p != HRT_SCHED_PRIORITY &&
        p != HRT_SCHED_RR &&
        p != HRT_SCHED_PRIORITY_RR) {
        return;
    }

    uint8_t order[HARDRT_MAX_TASKS];
    int yield_current = 0;
    hrt_port_crit_enter();

    const uint8_t count = ready_snapshot(order);
    readyq_reset_storage();
    g_policy = p;

    for (uint8_t i = 0u; i < count; ++i) {
        const int id = (int)order[i];
        _hrt_tcb_t *t = hrt__tcb(id);
        if (t == NULL || t->state != HRT_READY || id == HRT_IDLE_ID) continue;
        t->slice_left = t->timeslice_cfg;
        ready_push_tail(id);
    }

    const int cur = g_current;
    if (cur >= 0 && cur < HARDRT_MAX_TASKS && cur != HRT_IDLE_ID) {
        _hrt_tcb_t *t = hrt__tcb(cur);
        if (t != NULL && t->state == HRT_RUNNING) {
            t->slice_left = t->timeslice_cfg;
            /* A policy change is a scheduling point. The current task joins
             * the target policy at the tail when scheduler entry occurs. */
            g_explicit_yield = 1u;
            yield_current = 1;
            hrt__pend_context_switch();
        }
    }

    hrt_port_crit_exit();

    if (yield_current != 0) hrt_port_yield_to_scheduler();
}
void hrt_set_default_timeslice(const uint16_t t) { g_default_slice = t; }

/* ------------- Internal helpers used by scheduler/time/IPC ------------- */
void hrt__pi_set_effective_priority_locked(int id, uint8_t priority) {
    if (id < 0 || id >= HARDRT_APP_MAX_TASKS || priority >= HARDRT_MAX_PRIO) {
        hrt_error(ERR_INVALID_PRIO);
        return;
    }
    _hrt_tcb_t *t = &g_tcbs[id];
    const uint8_t old = t->prio;
    if (old == priority) return;
    if (t->state == HRT_READY && g_policy != HRT_SCHED_RR) {
        if (!ready_is_queued(id) || readyq_remove(&g_rq[old], id) != 0) {
            hrt_error(ERR_INVALID_STATE);
            return;
        }
        if (g_rq[old].count == 0u) g_ready_prio_mask &= ~(uint32_t)(1u << old);
        t->prio = priority;
        ready_push_tail_known_unqueued(id);
    } else {
        t->prio = priority;
    }
}

int hrt__pi_should_reschedule_locked(void) {
    if (g_policy == HRT_SCHED_RR || g_ready_prio_mask == 0u) return 0;
    const int cur = g_current;
    if (cur < 0 || cur >= HARDRT_APP_MAX_TASKS) return 1;
    if (g_tcbs[cur].state != HRT_RUNNING) return 1;
    return rq_first_ready_priority(g_ready_prio_mask) < g_tcbs[cur].prio;
}

void hrt__make_ready(const int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
    _hrt_tcb_t *t = &g_tcbs[id];
    if (t->state == HRT_READY || t->state == HRT_RUNNING || ready_is_queued(id)) {
        hrt_error(ERR_DUP_READY);
        return;
    }

    ready_q_t *q = &g_rrq;
    if (g_policy != HRT_SCHED_RR) {
        if (t->prio >= HARDRT_MAX_PRIO) {
            hrt_error(ERR_INVALID_PRIO);
            return;
        }
        q = &g_rq[t->prio];
    }
    if (q->count >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_RQ_OVERFLOW);
        return;
    }

#if HARDRT_DEBUG == 1
    dbg_make_ready_id = (uint32_t)id;
    dbg_make_ready_state = t->state;
#endif

    t->state = HRT_READY;
    t->slice_left = t->timeslice_cfg;
    readyq_push_tail_unchecked(q, id);
    if (g_policy != HRT_SCHED_RR) {
        g_ready_prio_mask |= (uint32_t)(1u << t->prio);
    }
}

void hrt__requeue_noreset(const int id) {
#if HARDRT_DEBUG == 1
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
#endif
    const _hrt_tcb_t *t = hrt__tcb(id);
#if HARDRT_DEBUG == 1
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        return;
    }
#endif
    if (t->state == HRT_READY && !ready_is_queued(id)) {
        ready_push_tail_known_unqueued(id);
    }
}

void hrt__requeue_front_noreset(const int id) {
#if HARDRT_DEBUG == 1
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
#endif
    const _hrt_tcb_t *t = hrt__tcb(id);
#if HARDRT_DEBUG == 1
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        return;
    }
#endif
    if (t->state == HRT_READY && !ready_is_queued(id)) {
        ready_push_front_known_unqueued(id);
    }
}

/* Prepare the outgoing running task exactly once before choosing its successor.
 * State + explicit-yield + slice exhaustion encode the current reschedule cause:
 * - blocked/sleeping/exited: do not requeue;
 * - already requeued by a racing wake: do not enqueue again;
 * - explicit yield: rotate to tail and refresh quantum;
 * - RR quantum expiry: rotate to tail and refresh quantum;
 * - otherwise: retain precedence at the front with remaining quantum untouched.
 */
void hrt__prepare_current_for_reschedule(void) {
    const int cur = g_current;
    if (cur < 0 || cur >= HARDRT_MAX_TASKS || cur == HRT_IDLE_ID) {
        g_explicit_yield = 0u;
        return;
    }

    _hrt_tcb_t *t = hrt__tcb(cur);
#if HARDRT_DEBUG == 1
    if (t == NULL) {
        hrt_error(ERR_TCB_NULL);
        g_explicit_yield = 0u;
        return;
    }
#endif
    if (t->state != HRT_RUNNING || ready_is_queued(cur)) {
        g_explicit_yield = 0u;
        return;
    }

    t->state = HRT_READY;
    const int rr_policy = (g_policy == HRT_SCHED_RR || g_policy == HRT_SCHED_PRIORITY_RR);
    if (g_explicit_yield != 0u) {
        t->slice_left = t->timeslice_cfg;
        ready_push_tail_known_unqueued(cur);
    } else if (rr_policy && t->timeslice_cfg > 0u && t->slice_left == 0u) {
        t->slice_left = t->timeslice_cfg;
        ready_push_tail_known_unqueued(cur);
    } else {
        ready_push_front_known_unqueued(cur);
    }

    g_explicit_yield = 0u;
}

int hrt__should_preempt_after_wake(const int woken_id) {
#ifdef HARDRT_TEST_HOOKS
    g_test_wake_preempt_decisions++;
#endif
    if (woken_id < 0 || woken_id >= HARDRT_MAX_TASKS) return 0;

    const int cur = g_current;
    if (cur < 0 || cur >= HARDRT_MAX_TASKS || cur == HRT_IDLE_ID) return 1;

    const _hrt_tcb_t *woken = hrt__tcb(woken_id);
    const _hrt_tcb_t *current = hrt__tcb(cur);
#if HARDRT_DEBUG == 1
    if (woken == NULL || current == NULL) {
        hrt_error(ERR_TCB_NULL);
        return 0;
    }
#endif
    if (current->state != HRT_RUNNING) return 1;

    if (g_policy == HRT_SCHED_PRIORITY || g_policy == HRT_SCHED_PRIORITY_RR) {
        return woken->prio < current->prio;
    }

    /* Global RR ignores priority. A newly READY task joins the global FIFO
       behind the running task and does not steal its remaining quantum. */
    if (g_policy == HRT_SCHED_RR) return 0;
    return 0;
}

int hrt__sleep_tick(void) {
    uint8_t trigger_pendsv = 0u;

    if (g_sleep_head == HRT_SLEEP_NONE) return 0;

    if (g_sleep_delta[g_sleep_head] > 0u) g_sleep_delta[g_sleep_head]--;

    while (g_sleep_head != HRT_SLEEP_NONE && g_sleep_delta[g_sleep_head] == 0u) {
        const int id = (int)g_sleep_head;
        _hrt_tcb_t *t = hrt__tcb(id);
        const hrt_timer_kind_t timer_kind = (hrt_timer_kind_t)g_timer_kind[id];
        const hrt_wait_cancel_fn_t cancel_fn = g_wait_cancel[id];
        void *const wait_context = g_wait_context[id];

        g_sleep_head = g_sleep_next[id];
        if (g_sleep_head != HRT_SLEEP_NONE) {
            g_sleep_prev[g_sleep_head] = HRT_SLEEP_NONE;
        }
        g_sleep_prev[id] = HRT_SLEEP_NONE;
        g_sleep_next[id] = HRT_SLEEP_NONE;
        g_sleep_delta[id] = 0u;
        timer_clear_locked(id);

#if HARDRT_DEBUG == 1
        if (t == NULL) {
            hrt_error(ERR_TCB_NULL);
            continue;
        }
#endif

        if (timer_kind == HRT_TIMER_WAIT) {
#if HARDRT_DEBUG == 1
            if (t->state != HRT_BLOCKED) hrt_error(ERR_INVALID_TASK);
#endif
            if (cancel_fn == NULL || cancel_fn(wait_context, id) != 0) {
                hrt_error(ERR_INVALID_STATE);
            }
            g_wait_result[id] = HRT_WAIT_TIMEOUT;
        } else if (timer_kind == HRT_TIMER_SLEEP) {
#if HARDRT_DEBUG == 1
            if (t->state != HRT_SLEEP) hrt_error(ERR_INVALID_TASK);
#endif
        } else {
            hrt_error(ERR_INVALID_STATE);
            continue;
        }

        /* Once one wake in this expiry batch has established that PendSV is
         * required, later wakes cannot revoke that decision. Keep their O(K)
         * READY insertion, but avoid repeating scheduler-policy work. Decide
         * before changing state for the first/preempt-relevant wake so the
         * wake-before-PendSV current-task edge remains correct. */
        const int should_switch = (trigger_pendsv == 0u)
                                      ? hrt__should_preempt_after_wake(id)
                                      : 0;
        hrt__make_ready(id);
        if (should_switch) trigger_pendsv = 1u;
    }

    /* Mutex timeout cancellation may withdraw an inherited priority from the
     * RUNNING owner, even when the expiring waiter itself does not outrank it.
     * Check the priority bitmap only on an expiry batch, not on every tick. */
    if (trigger_pendsv == 0u && hrt__pi_should_reschedule_locked() != 0) {
        trigger_pendsv = 1u;
    }
    return (int)trigger_pendsv;
}

int hrt__pick_next_ready(void) {
    int id = HRT_IDLE_ID;
    const int candidate = ready_pop();
    if (candidate >= 0) id = candidate;
#if HARDRT_DEBUG == 1
    dbg_pick = id;
#endif
    return id;
}

int hrt__get_current(void) { return g_current; }

void hrt__set_current(const int id) {
#if HARDRT_DEBUG == 1
    if (id < 0 || id >= HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_ID);
        return;
    }
#endif
    if (id < 0 || id >= HARDRT_MAX_TASKS) return;

    const int previous = g_current;
    if (previous == HRT_IDLE_ID && previous != id) {
        _hrt_tcb_t *idle = hrt__tcb(HRT_IDLE_ID);
        if (idle != NULL && idle->state == HRT_RUNNING) {
            idle->state = HRT_READY;
        }
    }

    _hrt_tcb_t *next = hrt__tcb(id);
#if HARDRT_DEBUG == 1
    if (next == NULL || (next->state != HRT_READY && next->state != HRT_RUNNING)) {
        hrt_error(ERR_INVALID_TASK);
        return;
    }
#endif
    next->state = HRT_RUNNING;
    g_current = id;
}

void hrt__inc_tick(void) { g_tick++; }
hrt_policy_t hrt__policy(void) { return g_policy; }
uint32_t hrt__cfg_core_hz(void) { return g_core_hz; }
hrt_tick_source_t hrt__cfg_tick_src(void) { return g_tick_src; }
uint32_t hrt__cfg_tick_hz(void) { return g_tick_hz; }

void hrt__save_current_sp(const uintptr_t sp) {
    const int cur = hrt__get_current();
    _set_sp(cur, (uint32_t *)sp);
#if HARDRT_DEBUG == 1
    dbg_id_save = cur;
    dbg_sp_save = (uint32_t)sp;
#endif
}

uintptr_t hrt__load_next_sp_and_set_current(const int next_id) {
    const uintptr_t sp = (uintptr_t)_get_sp(next_id);
    hrt__set_current(next_id);
#if HARDRT_DEBUG == 1
    dbg_id_load = next_id;
    dbg_sp_load = (uint32_t)sp;
#endif
    return sp;
}

void hrt__on_scheduler_entry(void) {
    hrt__prepare_current_for_reschedule();
}

__attribute__((noinline, used))
void hrt_error(const hrt_err code) {
    g_error = code;
#if HARDRT_STALL_ON_ERROR == 1
    for (;;) {}
#endif
}

#ifdef HARDRT_TEST_HOOKS
/* Hosted-only structural invariant check. This validates BOTH directions,
 * timer membership and detached-node hygiene after cancellation/expiry. No
 * allocator and no production-state changes; call only under a quiescent test
 * scheduler or from a task while the hosted kernel lock is owned. */
int hrt__test_sleepq_links_valid(void) {
    uint8_t seen[HARDRT_MAX_TASKS] = {0};
    uint8_t prev = HRT_SLEEP_NONE;
    uint8_t current = g_sleep_head;
    int count = 0;

    while (current != HRT_SLEEP_NONE) {
        if (current >= HARDRT_APP_MAX_TASKS ||
            seen[current] != 0u ||
            g_timer_kind[current] == (uint8_t)HRT_TIMER_NONE ||
            g_sleep_prev[current] != prev ||
            ++count > HARDRT_APP_MAX_TASKS) {
            return 0;
        }
        seen[current] = 1u;
        prev = current;
        current = g_sleep_next[current];
    }

    for (int id = 0; id < HARDRT_MAX_TASKS; ++id) {
        if (seen[id] != 0u) continue;
        if (g_timer_kind[id] != (uint8_t)HRT_TIMER_NONE ||
            g_sleep_prev[id] != HRT_SLEEP_NONE ||
            g_sleep_next[id] != HRT_SLEEP_NONE ||
            g_sleep_delta[id] != 0u) {
            return 0;
        }
    }
    return 1;
}

void hrt__test_set_tick(uint32_t v) { g_tick = v; }
uint32_t hrt__test_get_tick(void) { return g_tick; }
void hrt__test_reset_wake_preempt_decisions(void) { g_test_wake_preempt_decisions = 0u; }
uint32_t hrt__test_wake_preempt_decisions(void) { return g_test_wake_preempt_decisions; }

uint8_t hrt__test_task_base_priority(int id) {
    if (id < 0 || id >= HARDRT_APP_MAX_TASKS) return UINT8_MAX;
    return g_tcbs[id].base_prio;
}
uint8_t hrt__test_task_effective_priority(int id) {
    if (id < 0 || id >= HARDRT_APP_MAX_TASKS) return UINT8_MAX;
    return g_tcbs[id].prio;
}
uint8_t hrt__test_task_held_mutex_count(int id) {
    if (id < 0 || id >= HARDRT_APP_MAX_TASKS) return UINT8_MAX;
    return g_tcbs[id].held_mutex_count;
}
uint16_t hrt__test_task_slice_left(int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) return 0u;
    return hrt__tcb(id)->slice_left;
}

int hrt__test_ready_occurrences(int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) return 0;
    int count = 0;

    if (g_policy == HRT_SCHED_RR) {
        uint8_t current = g_rrq.head;
        for (uint8_t n = 0u; n < g_rrq.count; ++n) {
            if (current == HRT_RQ_NONE || current >= HARDRT_MAX_TASKS) break;
            if ((int)current == id) count++;
            current = g_rq_next[current];
        }
        return count;
    }

    for (int p = 0; p < HARDRT_MAX_PRIO; ++p) {
        const ready_q_t *q = &g_rq[p];
        uint8_t current = q->head;
        for (uint8_t n = 0u; n < q->count; ++n) {
            if (current == HRT_RQ_NONE || current >= HARDRT_MAX_TASKS) break;
            if ((int)current == id) count++;
            current = g_rq_next[current];
        }
    }
    return count;
}

int hrt__test_task_ready_queued(int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) return 0;
    return ready_is_queued(id);
}

uint32_t hrt__test_ready_prio_mask(void) { return g_ready_prio_mask; }

int hrt__test_task_state(int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) return -1;
    if (g_tcbs[id].slot_state != HRT_SLOT_USED) return -1;
    return (int)g_tcbs[id].state;
}

int hrt__test_slot_state(int id) {
    if (id < 0 || id >= HARDRT_MAX_TASKS) return -1;
    return (int)g_tcbs[id].slot_state;
}
#endif

uintptr_t hrt__schedule(const uintptr_t old_sp) {
    if (old_sp) {
#if HARDRT_DEBUG == 1
        if ((unsigned)g_current >= (unsigned)HARDRT_MAX_TASKS) {
            hrt_error(ERR_INVALID_ID);
        }
#endif
        _hrt_tcb_t *const cur = hrt__tcb(g_current);
#if HARDRT_DEBUG == 1
        if (!cur) hrt_error(ERR_TCB_NULL);
#endif
        _set_sp(g_current, (uint32_t *)old_sp);
        hrt__prepare_current_for_reschedule();
    }

    HRT_TIMING_READY_PICK_BEGIN();
    const int next_id = hrt__pick_next_ready();
    HRT_TIMING_READY_PICK_END();
#if HARDRT_DEBUG == 1
    dbg_id_save = g_current;
    dbg_sp_save = (uint32_t)old_sp;
    dbg_pick = next_id;
    if ((unsigned)next_id >= (unsigned)HARDRT_MAX_TASKS) {
        hrt_error(ERR_INVALID_NEXT_ID);
    }
#endif

    hrt__set_current(next_id);
    const uintptr_t sp_new = (uintptr_t)_get_sp(next_id);
#if HARDRT_DEBUG == 1
    dbg_id_load = next_id;
    dbg_sp_load = (uint32_t)sp_new;
#endif
    return sp_new;
}
