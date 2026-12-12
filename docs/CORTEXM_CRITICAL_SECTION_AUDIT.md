# Cortex-M critical-section and bounded-work audit (v0.7 development)

**Status:** source-level inventory and **structural work ceilings only**.
No number below establishes worst-case execution time (WCET), IRQ-arrival
latency, task response time, or a supported numeric BASEPRI-blocking bound.
The STM32H755 diagnostics measure specific configurations; they cannot
replace instruction-level/memory/cache and interference proof.

The repository's deterministic source guard is:

```bash
python3 scripts/audit_cortexm_critical_sections.py --self-test
python3 scripts/audit_cortexm_critical_sections.py
python3 scripts/audit_cortexm_critical_sections.py \
    --task-capacity 8 --max-mutexes-held 8 \
    --queue-item-bytes 16 --expiries 8 --json
```

All files, functions and callsite counts are checked against the current source.
Changing a mask entry site, adding an unexpected C caller or removing a
sensitive helper requires deliberate source review and updating the guard.
This is **not** automated control-flow, timing or balance verification.
Run the audit again after a source/configuration change; never preserve
generated logs as permanent history.

## Hardware/port boundary

The reference Cortex-M port is
`src/port/cortex_m/port_cortexm.c`, the scheduler assembly is
`src/port/cortex_m/hrt_pendsv_handler.s`.

- `hrt_port_crit_enter()` saves the pre-entry BASEPRI at **outermost**
  nesting, raises it using `BASEPRI_MAX`, then increments the nest count.
  `hrt_port_crit_exit()` restores the saved mask at the matching outermost
  exit. A pre-existing *stricter* mask must not be weakened. A supported
  kernel-aware ISR may use this nesting contract.
- Default port configuration uses four implemented NVIC priority bits and
  `HARDRT_MAX_SYSCALL_IRQ_PRIO=5` (effective BASEPRI `0x50`).
  These are **configuration defaults**, not immutable architectural facts.
  IRQs numerically below the ceiling remain unmasked and must **not**
  call HardRT kernel-aware APIs or manipulate kernel queues.
- PendSV separately raises/restores BASEPRI in assembly during the scheduler
  save/select/restore path. This mask interval is **not** counted in the
  43 explicit C `hrt_port_crit_enter()` callsites below.
- `SysTick_Handler()` calls the tick core via `hrt__tick_isr()` at its
  configured exception priority. The external-tick API
  `hrt_tick_from_isr()` enters the C critical-section guard first.
  They are distinct timing/interference paths.
- The optional `HARDRT_CORTEXM_CRIT_PROFILE` instruments **two
  synchronized DWT windows** per outermost critical section:
  (a) the original interior, sampled after BASEPRI raise/barrier and
  before restoration (the 0.6 sync `masked_*` data keep this definition);
  (b) a new **raise-to-restore inclusive bracket**, sampled immediately
  before `BASEPRI_MAX` and after BASEPRI restore plus DSB/ISB barrier.
  The latter includes port instrumentation/instructions and possible delay
  **after unmask**. Consequently, it is an observed *bracketing envelope*,
  **not** an instruction-precise architectural interrupt-blocking interval
  or a formal upper bound. GDB/CSV evidence validates that the bracket
  is not shorter than the interior **for every sample**, along with
  pre-entry/restored BASEPRI, and separately reports both min/avg/max
  distributions. This diagnostic remains opt-in and does not change
  unprofiled production behavior.
- Neither C profiler captures PendSV assembly masking or direct SysTick
  execution under its own exception priority; those need separate evidence.
- `HARDRT_STALL_ON_ERROR=ON` can intentionally stall on an invariant fault.
  Every bounded-path statement here assumes valid application/configuration
  inputs and no fatal fault. Fault handling is a separate system decision.

## Exact explicit-C masking-entry inventory

Current `develop` source has **43 callsites in 8 C source files**,
verified by `scripts/audit_cortexm_critical_sections.py`:

| Source file | Functions entering the critical section | Entries |
|---|---|---:|
| `src/core/hardrt_core.c` | `hrt_sleep` (1), `hrt_delay_until` (2), `hrt_task_delete` (1), `hrt_set_policy` (1) | 5 |
| `src/core/hardrt_lifecycle.c` | `hrt_create_task` (1) | 1 |
| `src/core/hardrt_sched.c` | `hrt_tick_from_isr` (1) | 1 |
| `src/core/hardrt_sem.c` | `hrt_sem_try_take` (1), `hrt_sem_take` (1), `hrt_sem_take_until` (2), `_give_common` (1) | 5 |
| `src/core/hardrt_mutex.c` | `hrt_mutex_try_lock` (1), `hrt_mutex_lock` (1), `hrt_mutex_lock_until` (2), `hrt_mutex_unlock` (1) | 5 |
| `src/core/hardrt_queue.c` | `hrt_queue_try_send` (1), `hrt_queue_try_send_from_isr` (1), `hrt_queue_send` (1), `hrt_queue_send_until` (2), `hrt_queue_try_recv` (1), `hrt_queue_try_recv_from_isr` (1), `hrt_queue_recv` (1), `hrt_queue_recv_until` (2) | 10 |
| `src/core/hardrt_event.c` | `hrt_event_get` (1), `event_set_common` (1), `hrt_event_clear` (1), `hrt_event_wait` (2), `hrt_event_wait_until` (2), test-only `hrt__test_event_register_waiter` (1) | 8 |
| `src/core/hardrt_notify.c` | `notify_common` (1), `hrt_task_notify_wait` (2), `hrt_task_notify_wait_until` (2), `hrt_task_notify_take` (1), `hrt_task_notify_take_until` (2) | 8 |

**Important:** this is a source inventory, not 43 nested critical sections
on any given call. Functions may take different branches, and helper calls
execute within an already masked outer scope. ISR and PendSV paths also
require separate analysis.

## Dimensions and structural upper envelopes

Use these dimensions **from the actual compiled/application configuration**:

- `N = HARDRT_APP_MAX_TASKS`: application-task capacity; `1 <= N <= 254`.
  The idle slot is **not** an application task and is excluded from `N`.
- `M = HARDRT_MAX_MUTEXES_HELD`: simultaneously owned mutexes per task,
  `1 <= M <= 32`. The current default is 8.
- `Q = queue.item_size`: application-selected **bytes per item** copied
  under BASEPRI, on a successful enqueue or dequeue. The public queue API
  does not impose a universal numerical Q ceiling.
- `W <= N`: registered waiters on an event.
- `K <= N`: sleepers/waiters expiring on the same tick.
- `P`: number of configured priority classes (selection uses a bitmap
  in fixed-priority modes and a global FIFO for global RR).

Conservative per-operation **source-work envelopes** for valid state:

| Operation/path | Source-level bound | Qualification implication |
|---|---|---|
| READY push/pop and priority bitmap selection | `O(1)` | Instrumented scheduler profile; does not include full PendSV |
| READY removal, task re-prioritization | up to `N` FIFO nodes per removal | Can occur during priority inheritance |
| Delta sleeper insert | up to `N` nodes visited; `O(N)` | Stable equal-deadline FIFO insertion retained |
| Delta sleeper cancellation | predecessor/target/successor updates; `O(1)` | One private predecessor byte per task; preserves delta accounting under kernel lock |
| Task creation | `O(N)` stack-overlap / slot checks | `hrt_create_task` wrapper holds a critical section during creation |
| Scheduler policy switch | `O(N+P)` READY snapshot/rebuild | Entire policy transition executes under one mask |
| Semaphore or task notification wake | `O(1)` timeout-list cancellation plus primitive wake bookkeeping | Timed-wake cost remains workload/configuration-dependent |
| Queue send/receive | copy exactly `Q` bytes on success, plus `O(1)` timer cancellation and queue work | No universal numeric masked-time bound without qualified Q and memory configuration |
| Event set/ISR set | up to `W <= N` event waiters scanned, each with `O(1)` timeout unlink: `O(W)` | Previously quadratic deep cancellation is now linear structurally, but physical timing requires requalification |
| Mutex owner donation propagation | at most `N` owner-chain nodes; each may inspect at most `M*N` waiters and perform bounded READY removal | Conservative bookkeeping walk envelope `(M+1)*N²`, **not** cycles |
| Contended mutex unlock | may propagate to old and new owner, plus `O(1)` timer unlink and READY publication | Conservatively two donation envelopes plus `O(N)` for primitive FIFO/READY operations; not the uncontended result |
| Single mutex timeout | FIFO waiter removal `O(N)`, PI donation withdrawal `O((M+1)*N²)` | Executes from timeout callback inside tick processing |
| Tick processing with `K` expiries | `O(K)` normal expiry/READY work **plus** cancellation callbacks; conservatively `O(K*((M+1)*N²+N))` | Do not substitute the no-expiry tick benchmark for mass timeout costs |

The walker in the audit script emits intentionally loose **visit-count
envelopes**, not operation counts converted into cycles. The predecessor
array makes arbitrary timer removal constant-time in the common core
for valid timer membership and serialized mutation; insertion remains
linear and expiry callbacks retain their primitive-specific costs.
The hosted `hrt__test_sleepq_links_valid()` hook checks both directions,
timer membership and detached nodes after head, middle and tail mutations. In particular,
a donation propagation can include READY-queue rearrangement. Tight
configuration-specific limits require a controlled scenario that reaches
each claimed population and the actual compiled code/path. Derived
`O(·)` complexity does **not** automatically imply an acceptable interrupt
masking time at `N=32` or `N=254`.

### Queue-copy policy

Keep v0.6's documented recommendation to use **pointer/index queues** for
larger payloads. Treat `Q` as a supported-system qualification parameter:
for any claimed bound, define an explicit maximum copied item size, the
memory and cache placement of queue buffer/source/destination, alignment,
the library and compiler flags, and a tested upper path cost. Simply
choosing `Q=1024` in the old diagnostic does not establish a safe
general-purpose 1024-byte limit.

### Mutex blocking is a different term

A finite *kernel masked interval* does not bound application time holding a
mutex. The existing conditional application model remains:

```text
K_owner <= N - 1
B_mutex <= K_owner * (H + D)
```

`H` must independently bound the **elapsed time** for every relevant
owner's remaining mutex tenure, including nested waits and interference.
`D` must bound each handoff-to-actual-successor-dispatch delay. Both
can be infinite if the workload allows unbounded execution or starvation.
The existing fail-closed calculator
[`scripts/mutex_blocking_bound.py`](../scripts/mutex_blocking_bound.py)
**requires externally justified H and D**; the DWT observations below
cannot be used as those values.

### Application-level response-time analysis (not yet justified)

For a fixed-priority task set under explicit finite interference assumptions,
an illustrative workload analysis may use a recurrence of the form:

```text
R_i = C_i + B_i
    + sum_{h in higher_priority_tasks} ceil((R_i + J_h) / T_h) * C_h
    + I_higher_priority_irqs(R_i)
```

Here all `C`, `B`, `J`, `T` and IRQ-arrival/service terms require
**independent conservative justification**, not measured averages. Select
a scheduling-policy-appropriate recurrence and ensure no double counting
of IRQ/ownership interference inside H, D, B and task execution costs.
Global RR has **no PI-based priority-inversion guarantee**.
This repository currently does **not** supply qualified numerical
`R_i` for an application.

## Evidence already available and gaps

- Published v0.6.0 hardware: **16/16 functional, 52/52 benchmark** baseline.
- v0.7 development PR #115: **16/16 functional, 56/56 benchmark**, physically
  recorded at source `f563967c`; old runner classified four benchmarks
  incorrectly, and its accounting was corrected. Observed not WCET.
- PR #116 nested priority-IRQ pilot: **2/2 diagnostic PASS** at source
  `adc8b3be`; average software ISR-marker-to-task response increased
  by 3,748 cycles (64 MHz) for a synthetic high-priority ISR.
- PR #117 BASEPRI masking pilot: **3/3 diagnostic PASS** at source
  `1fc959ae`; synthetic masked/unmasked software-pend-to-C-handler
  average delta 3,416 cycles (64 MHz), plus separate work cost.
- PR #119 timed event mass-wake pilot: 1/8/16/32 timed waiters,
  10,000 samples each; W=32 equal-deadline FIFO wake interior averaged
  14,134 cycles at 64 MHz (220.84 µs), measured before this optimization.
- PR #120 adverse reverse-deadline unlink: 1/8/16/32 timed waiters,
  10,000 samples each; W=32 interior averaged 26,176 cycles at 64 MHz
  (409.0 µs) **before optimization**. Both #119/#120 are instrumented
  pilot measurements, not WCET.
- Existing sync benchmark: 14 uncontended operation metrics (API and
  inside-critical diagnostics) at representative payload sizes
  `4/16/64/256/1024` bytes, not a contended/mass-wake maxima campaign.
- All the above measurements exclude at least some effects needed for a
  fully specified device, cache, FPU, memory layout, IRQ arrival budget,
  peripheral assertion and full **edge-to-edge** mask guarantees.

**Not yet qualified:** contended PI donation/withdrawal and multiple timeout
cases as a function of `N/M`; optimized event mass wake with timed waiters
(including FIFO and reverse-deadline cases) requires new, same-board physical
comparison; edge-to-edge masked interval; queue-copy
memory-placement envelope; application-specific finite H/D; compositional
schedulability under higher-priority IRQ and task arrivals.

## v0.7 release-readiness boundary

1. **Audit:** the source guard must pass on the frozen candidate and any
   new masked callsite/helper implementation must be reviewed.
2. **Software:** required CI, deterministic test/fixture coverage and
   source-vs-documentation/API check must pass at the candidate SHA.
3. **Hardware:** only a **full unfiltered** STM32 qualification at the
   required frozen SHA can support release evidence. `--only masking` and
   `--only interference` are supplemental and never substitute for it.
4. **Claims:** do not call recorded maximum DWT samples an application
   WCET, kernel-wide upper bound or unconditional finite mutex tenure.
   Unjustified numerical assumptions remain an explicit open gate
   for a fully timing-qualified configuration.
5. **Automation:** after qualified `develop` promotion to `main`, the
   existing `VERSION`-based release process should run automatically.
   Do not add a manual tagging step or track raw historical log archives.

Current development `VERSION` is **0.6.0**. Do not increment it or promote
to `main` as part of this source-audit PR. Issues #50-#54 remain open for
the deeper hardware and application-specific qualification coverage.
