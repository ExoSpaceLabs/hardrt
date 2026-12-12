#ifndef HARDRT_KERNEL_INTERNAL_H
#define HARDRT_KERNEL_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "hardrt.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Kernel-private TCB-slot ownership. Slot allocation is deliberately separate
 * from task execution state: an EXITED task may continue to own its slot until
 * the kernel reclaims it for a later creation. Slot ownership is allocation /
 * lifetime metadata; normal scheduling, wake, and tick paths rely on task state
 * and queue membership instead of consulting it.
 */
typedef enum {
    HRT_SLOT_UNUSED = 0,
    HRT_SLOT_USED
} hrt_slot_state_t;

/*
 * Kernel-private task execution states. A value is meaningful only while the
 * containing TCB slot is HRT_SLOT_USED.
 */
typedef enum {
    HRT_READY = 0,
    HRT_RUNNING,
    HRT_SLEEP,
    HRT_BLOCKED,
    HRT_EXITED
} hrt_state_t;

typedef int (*hrt_wait_cancel_fn_t)(void *context, int task_id);

/* Kernel-private task control block. Ports may access this only through the
 * private core/port contract; applications must never depend on its layout. */
typedef struct {
    uint32_t *sp;
    uint32_t *stack_base;
    size_t stack_words;
    void (*entry)(void *);
    void *arg;
    uint32_t wake_tick;
    uint32_t notify_value;
    uint16_t timeslice_cfg;
    uint16_t slice_left;
    uint8_t prio;              /* effective scheduling priority */
    uint8_t base_prio;         /* creation priority */
    uint8_t held_mutex_count;
    hrt_mutex_t *held_mutexes[HARDRT_MAX_MUTEXES_HELD];
    hrt_mutex_t *waiting_mutex;
    uint8_t state;
    uint8_t slot_state;
    uint8_t notify_pending;
    uint8_t notify_waiting;
} _hrt_tcb_t;

/* HARDRT_APP_MAX_TASKS is the number of creatable application tasks.
 * HARDRT_TOTAL_TASKS adds exactly one private idle slot. HARDRT_MAX_TASKS is
 * retained publicly as the legacy total-slot compatibility macro. */
#define HARDRT_TOTAL_TASKS HARDRT_MAX_TASKS
#define HRT_IDLE_ID HARDRT_APP_MAX_TASKS
#define HARDRT_IDLE_STACK_WORDS 64u

#if HARDRT_TOTAL_TASKS != (HARDRT_APP_MAX_TASKS + 1)
#error "HardRT internal task capacity must be application tasks + one idle slot"
#endif

_hrt_tcb_t *hrt__tcb(int id);
uint32_t *_get_sp(int id);
void _set_sp(int id, uint32_t *sp);

int hrt__get_current(void);
int hrt__current_running_app_task(void);
void hrt__set_current(int id);
void hrt__make_ready(int id);
void hrt__pi_set_effective_priority_locked(int id, uint8_t priority);
int hrt__pi_should_reschedule_locked(void);
void hrt__requeue_noreset(int id);
void hrt__requeue_front_noreset(int id);
void hrt__prepare_current_for_reschedule(void);
int hrt__should_preempt_after_wake(int woken_id);
int hrt__sleep_tick(void);
int hrt__wait_timeout_arm_locked(int task_id,
                                 hrt_tick_t distance,
                                 hrt_wait_cancel_fn_t cancel_fn,
                                 void *context);
void hrt__wait_satisfied_locked(int task_id);
hrt_wait_result_t hrt__wait_result_take_locked(int task_id);
int hrt__pick_next_ready(void);
void hrt__on_scheduler_entry(void);

void hrt__inc_tick(void);
hrt_policy_t hrt__policy(void);
uint32_t hrt__cfg_core_hz(void);
hrt_tick_source_t hrt__cfg_tick_src(void);
uint32_t hrt__cfg_tick_hz(void);
void hrt__tick_isr(void);

void hrt__save_current_sp(uintptr_t sp);
uintptr_t hrt__load_next_sp_and_set_current(int next_id);
uintptr_t hrt__schedule(uintptr_t old_sp);

#ifdef HARDRT_TEST_HOOKS
int hrt__test_sleepq_links_valid(void);
void hrt__test_set_tick(uint32_t v);
uint32_t hrt__test_get_tick(void);
uint16_t hrt__test_task_slice_left(int id);
int hrt__test_ready_occurrences(int id);
int hrt__test_task_ready_queued(int id);
uint32_t hrt__test_ready_prio_mask(void);
int hrt__test_task_state(int id);
uint8_t hrt__test_task_base_priority(int id);
uint8_t hrt__test_task_effective_priority(int id);
uint8_t hrt__test_task_held_mutex_count(int id);
int hrt__test_slot_state(int id);
void hrt__test_reset_kernel_state(void);
int hrt__test_kernel_state(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* HARDRT_KERNEL_INTERNAL_H */
