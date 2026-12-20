# STM32H755 Manual Validation

HardRT's hosted Linux/POSIX tests are automatic. STM32H755 runtime validation remains manual until a hardware CI runner exists. Cross-compilation proves firmware builds and links; it does not prove interrupt, PendSV, GPIO, clock, synchronization, or board behavior.

The supported manual target is NUCLEO-H755ZI-Q, exercising CM7 while CM4 is held in reset.

## One human-facing runner

Run from the repository root:

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --clean-builds
```

This is the canonical **release qualification** command. It owns build, flash, OpenOCD/GDB sessions, functional validation, all timing/profile images, result parsing, evidence capture, and final console/report summaries. Event/notification profiling is part of this runner rather than a second procedure.

### Modes

```text
(no --only)       = functional + benchmark
--only functional = functional only
--only benchmark  = benchmark only
```

The board probe always runs first. Only the default unfiltered mode is release-candidate evidence; filtered modes are development shortcuts.

## v0.7 controlled higher-priority IRQ diagnostic (development only)

Two new Cortex-M7 images compare *the same* TIM2 ISR software-timestamp
to high-priority semaphore-waiter continuation path. They do **not** enter
the existing mandatory 16-functional/56-metric release matrix yet.

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only interference --clean-builds
```

This one command probes ST-LINK, builds/flashes the two images, executes
10,000 samples each by default, checks error/status/count constraints,
and generates a run-local `qualification.md` and `timing_metrics.csv`.
Expected **development** verdict: probe PASS, 2/2 benchmark cases PASS,
0 failures. The 16 functional cases are intentionally **NOT RUN**.
This filtered run must **not** be published as a full release qualification.

- `irq_baseline`: TIM2 interrupt at NVIC priority 12; external kernel tick
  configuration (SysTick disabled); no artificial competing IRQ.
- `irq_hp_nested`: the same TIM2 marker precedes software-pending an NVIC
  TIM3 IRQ at priority 5. TIM2 first marks the semaphore waiter READY
  and requests PendSV, then software-pends TIM3; the higher-priority ISR
  must nest before the awakened task can dispatch. TIM3 executes 128 deterministic work
  iterations and uses **no HardRT API**. One TIM3 execution per sample is
  required, and the GDB record checks the exact execution count.
- Result ABI records TIM3 payload min/avg/max as a separate submetric.
  That payload measurement **excludes** its own stats-bookkeeping overhead,
  while the end-to-end TIM2-to-task metric includes the complete
  nested interrupt and bookkeeping.
- Because software pending occurs *inside* TIM2, neither measurement
  captures external hardware assertion-to-ISR-entry time, actual ISR-exit
  timestamps, or an architectural worst-case blocking guarantee.
  The two images should only be compared under identical board, clocks,
  memory/cache/FPU configuration and other IRQ load.

This is the first controlled interruption fixture for #51/#53, not
completion of their higher-priority IRQ/BASEPRI interference or formal
schedulability checklist. Physical validation and repeatability review
are required before adopting it into the mandatory release matrix.

## v0.7 BASEPRI critical-section / IRQ-entry diagnostic (development only)

This additional Cortex-M7 fixture verifies the **priority-ceiling behavior** and
measures an artificial interrupt-arrival-to-C-handler-marker interval with and
without a controlled masked critical section. Its three samples/scenarios are
**not** part of the mandatory 16-functional/56-metric release matrix yet.

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only masking --clean-builds
```

The runner probes the target, builds/flashes one dedicated firmware image,
collects 10,000 samples in each of the following three cases, verifies
GDB/firmware status and NVIC/BASEPRI metadata, and writes
`qualification.md` and `timing_metrics.csv` in the usual untracked run folder:

- `low_unmasked`: pend TIM3 at NVIC priority **one below HardRT's
  actual runtime BASEPRI ceiling** (numerically `ceiling + 1`) with no
  critical section. The IRQ must enter with BASEPRI zero.
- `low_masked`: pend the **same TIM3** while a HardRT critical section
  has raised BASEPRI. Confirm it remains pending during 128 synthetic
  CPU-work iterations and runs only after the outer critical-section exit.
  The handler must see restored BASEPRI zero.
- `high_masked`: pend TIM2 at NVIC priority **one above the ceiling**
  (numerically `ceiling - 1`) while the same critical mask is active.
  It must run with the actual ceiling still installed, without calling
  any kernel API from the ISR.

The program selects priorities from the **runtime** BASEPRI threshold, checks
the actual interrupt count and observed BASEPRI in each case, and records
the software timestamp-to-first-C-level-handler-marker DWT interval. The
masked-work duration is a separate fourth diagnostic CSV row. All three
cases must reach the requested sample count and emit a unique PASS.

**Expected development result:** board probe PASS, 3/3 benchmark cases PASS,
0 failures. The 16 functional contracts intentionally remain NOT RUN.
`--only masking` is never valid full release qualification evidence.

**Interpretation:** no external interrupt assertion is instrumented.
The timestamp precedes `NVIC_SetPendingIRQ()`, and the handler marker is
inside C after exception entry/prologue. The measured masked response
includes software pending, synthetic work, stats bookkeeping, priority
mask release, exception entry and compiler/port overhead; it is **not**
a WCET bound, representative application critical-section limit, or
kernel-independent interrupt latency. No claims about real peripheral
arrival-to-ISR response or arbitrary nested IRQ workloads follow from it.
The fixture uses the uninstrumented HardRT production library,
SysTick-disabled external tick configuration, and two software-pended
interrupts; it must still be physically tested on the NUCLEO-H755ZI-Q.

This is incremental evidence for #51/#53. The existing BASEPRI *functional*
contract and its production hardware validation remain separate. Broader
interference scenarios, complete build/cache/FPU/memory metadata, and
analytical blocking bounds remain open.

## v0.7 timed event mass-wake paired BASEPRI windows (development-only)

`--only event-timed` is a new H755 diagnostic that compares event flag
wakeups with **1, 8, 16 and 32 actual blocked timed waiters**. It is not
part of the mandatory 16-functional/56-metric release qualification suite.

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only event-timed --clean-builds --debug-timeout 180
```

The runner flashes four independent images, each with a
`HARDRT_CORTEXM_CRIT_PROFILE=ON` instrumented HardRT library. One lower-
priority controller software-pends a priority-12 TIM2 ISR that calls
`hrt_event_set_from_isr` with precisely `W` higher-priority event waiters
blocked on `hrt_event_wait_until`. All W waits have long future deadlines,
but `HRT_TICK_EXTERNAL` has **no driven tick**, so they never expire.
Each satisfied waiter must be unlinked from the **delta timeout queue**
while event-set executes under BASEPRI, then resume and re-arm its wait.
The next sample begins only when all W waiters have re-blocked.

The firmware asserts `W` registered waiters before every sample,
one ISR event set, all W wakes, successful waiter re-arming, no stale event
flags and exactly one profiled outer critical section in the set path.
The GDB record validates **two synchronized DWT windows** per event set:
the original inside-critical interval, and a raise/restore **bracket**.
The profile records per-sample min/average/max, paired sample counts, error
code, IRQ/wake counts, and that BASEPRI was zero before entry and after
restoration. CSV export rejects missing/invalid W=1/8/16/32 records and
writes **8 metric rows for 4 images**. CLI-level regression tests reject
wrong sample counts, missing bracket metadata, inverted ranges and
incorrect adverse-order provenance.

**Expected filtered result:** board probe PASS, 4/4 diagnostic benchmark
cases PASS, 0 failures; 16 functional cases deliberately NOT RUN.
For a first physical run, retain the default 10,000 samples and use
`--debug-timeout 180` to allow for the 32-waiter workload.

**Measurement boundary:** the existing inside-critical DWT window starts
**after** the port raises BASEPRI and ends **before** restoration.
The additional bracket samples **immediately before** the BASEPRI_MAX raise
and **after** restoring BASEPRI and the DSB/ISB barrier. It includes mask
entry/exit and the corresponding profiled instructions, so its recorded
duration is an **observed inclusive envelope** of the masked portion,
not an exact hardware masked interval: an interrupt immediately after
restoration can extend the bracket. Neither window includes true peripheral
IRQ-arrival time or establishes WCET. The bracket is checked to be no shorter
than the corresponding interior interval **on every individual sample**.
`W` is the number of actual timed waiters, not configured idle slots.
The data are diagnostics reviewed against
[the structural audit](CORTEXM_CRITICAL_SECTION_AUDIT.md), not complete
release qualification.

## v0.7 adversarial timed-event delta unlink (development-only)

Follow-up to the physically qualified W=1/8/16/32 timed mass-wake pilot
(PR #119). The earlier scenario uses equal future deadlines and wakes
waiters in registration order. That normally unlinks the **head** of the
sorted delta timeout queue; those earlier pre-optimization measurements
did not exercise the source-level maximum traversal length.

This additional diagnostic uses the same event fixture and instrumented
port, but `HRT_EVENT_TIMED_ADVERSE_ORDER=1` assigns each waiter a **unique
future absolute deadline in strictly descending registration order**:

```text
event FIFO order:        waiter 0, waiter 1, ..., waiter W-1
timeout queue order:     waiter W-1, ..., waiter 1, waiter 0
event mass-wake unlink:  tail first, then tail, ..., finally head
```

The deadlines remain in the future because the external tick is not
driven. A controller checks the registration order on every iteration
before software-pending TIM2; every waiter must wake successfully,
return from its timed wait and re-arm before the next iteration.
Before the production O(1) timer cancellation optimization merged in
PR #121, this was an adverse scenario requiring
**W+(W-1)+...+1 = W(W+1)/2** timeout-list search visits.
On the current optimized `develop`, cancellation follows predecessor links
and is O(1) regardless of deadline order; this test now serves as
a regression against reintroducing deep-unlink amplification.

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only event-timed-deep --clean-builds --debug-timeout 180
```

Expected result: board probe PASS, 4/4 diagnostic cases PASS for real
timed waiter counts W=1,8,16,32, 10,000 samples each, no kernel error,
four verified flashes and complete `timing_metrics.csv` with
`event_timed_deep_*` entries. The GDB result explicitly includes
`event_timed_adverse_order=1`; CSV export rejects an incorrect or
missing ordering marker. The existing `--only event-timed` continues
to select `event_timed_adverse_order=0`.

**Scope:** this diagnostic records both the legacy interior and the
newly bracketed BASEPRI raise/restore interval. Neither is exact
architectural masking time; no peripheral IRQ arrival, real timeout
expiry, PI donation, higher-priority ISR interference or numeric WCET
is established. The bracket can include unmasked post-restore delay.
Differences between FIFO and reverse-deadline samples are *observed*
costs, not formal upper bounds. This mode does not expand the mandatory
16-functional/56-benchmark release matrix.

## v0.7 simultaneous timed expiry and mutex PI withdrawal (development-only)

`--only timeout-batch-sem` and `--only timeout-batch-mutex` exercise
**actual** deadline expiry processing in a software-pended TIM2 ISR,
not merely event satisfaction that cancels a future timeout.
Both run at **K = 1, 8, 16, 32 actual blocked timed waiters** and
10,000 synthetic external ticks per workload by default. The STM32
TIM2 hardware timer is **not configured or running**.

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only timeout-batch-sem --clean-builds --debug-timeout 180

./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only timeout-batch-mutex --clean-builds --debug-timeout 180
```

All waiters have priority 0; one controller has base priority 2.
In **sem** mode, each of K waiters calls `hrt_sem_take_until` on an
empty semaphore with deadline `hrt_tick_now() + 1`.
The controller software-pends a priority-12 TIM2 interrupt exactly once
per sample. Its handler invokes `hrt_tick_from_isr` and asserts that
the HardRT tick advanced by one, all K semaphore timeouts were unlinked,
and exactly **one outer BASEPRI critical section** was profiled. Each
woken task must observe `HRT_WAIT_TIMEOUT` and re-arm before the next
tick. K genuine timeout callbacks therefore occur in one tick batch.

In **mutex** mode, the controller owns a mutex and then spawns K
priority-0 timed mutex waiters. It is priority-2 at creation; after
these waiters block on the owned mutex, priority inheritance must
donate priority **0** to the controller. TIM2 expiry removes all K
waiters, invokes the real mutex timeout cancel callback, withdraws
their donation and restores effective owner priority to **2** before
the handler completes. Each waiter observes timeout, then re-arms
and re-establishes the donation before the following sample.

The diagnostic reads the private `_hrt_tcb_t` priority **only** to
verify this controlled benchmark workload. No private TCB layout is
exposed through the public HardRT headers or installed application
API. A second diagnostic-only profile in `src/core/hardrt_mutex.c`
samples the DWT cycle count of each **individual
`propagate_locked(owner)` call** during timed lock donation, and
during the timeout callback's withdrawal. This isolates PI propagation
bookkeeping, but **not** the entire `hrt_mutex_lock_until` task-side
critical section or owner dispatch/tenure. The prior contended
handoff benchmark covers a different path.

Each of the four physical images emits the two paired DWT metrics
`tick_expiry_critical_interior` and
`tick_expiry_basepri_raise_restore_bracket`. The semaphore mode
produces **8 CSV rows** for 4 images. The mutex mode additionally
emits per-propagation `mutex_pi_donation_propagation` and
`mutex_pi_timeout_withdrawal_propagation` metrics, yielding **16
CSV rows** for 4 images.

The mutex donor profiler must observe exactly `K * (samples + 1)`
donation calls (initial arming and re-arm after every tick), and
`K * samples` withdrawal calls from true timeout callbacks.
GDB/CSV rejects mismatched counts or nonpositive/inverted DWT ranges,
missing initial/restored BASEPRI=0, K * samples timeout wakeups,
incorrect final tick, or owner priority **0→2** in mutex mode
(**2→2** in semaphore mode).

**Expected filtered result per mode:** board probe PASS,
4/4 diagnostic benchmarks PASS, 0 firmware errors, 16 functional
tests deliberately NOT RUN. Both modes are separate development-only
qualifications and never increase the mandatory 16/56 release suite.

**Limitations:** the two values are instrumented interior and
pre-raise-to-post-restore bracketing elapsed cycles, not exact
architectural masking or WCET. The bracket may include unmasked
post-restore delay. Real hardware timer arrival, arbitrary ISR
interference, all mutex-owner chain shapes and worst-case callback
cost are not covered. The same-tick batch uses equal deadlines and
one owner; more complex PI chains still require independent analysis.

### Single-command v0.7 RT-gap diagnostic campaign

To exercise all four independent development-only matrix families on a
frozen commit with **one probe, one qualification report and one evidence ZIP**,
run:

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 \
  --only rt-gaps --clean-builds --debug-timeout 180
```

This sequentially runs:

- 4 FIFO timed event mass-wake images (W=1,8,16,32).
- 4 reverse-deadline timed event mass-wake images (W=1,8,16,32).
- 4 true same-tick timed semaphore expiry images (K=1,8,16,32).
- 4 true same-tick timed mutex expiry/PI withdrawal images (K=1,8,16,32).

**Expected:** board probe PASS, **16/16 diagnostic benchmarks PASS**,
zero firmware errors, 16 verified flashes, **40 machine-readable timing
metrics** in `timing_metrics.csv` (8 + 8 + 8 + 16), all sourced from the
exact same HardRT revision and stored under one ZIP. The final CSV
is fail-closed if any of the four sets is incomplete or inconsistent.
This is **not the mandatory 16 functional + 56 benchmark release suite**,
despite the coincidental number 16; no functional tests run in this mode.
Rerun an individual `--only` mode above when diagnosing failures.

## Synchronization timing: integrated release matrix and scoped development shortcut

The canonical full/unfiltered runner includes all 14 synchronization metrics
automatically within its benchmark suite. During development, just the same
[STM32 synchronization image](SYNC_TIMING_BENCHMARK.md) can be run separately:

```bash
./scripts/stm32_sync_benchmark.sh \
  /home/dev/STM32Cube/Repository/STM32CubeH7 --samples 10000
```

The canonical suite includes **56 required benchmark metrics across 43 firmware
images**: the historical 38 measurements/images plus the new 14 synchronized
metrics in one additional build/flash image. The standalone command is a
**development shortcut only**. It uses the same opt-in instrumented library
and captures a separate SHA-keyed report/CSV under
`validation/stm32/sync_benchmarks/`. Neither runner needs credentials or
mutates remote branches.

## Release qualification: summarize, then discard

Qualify the final source on real hardware **before** promoting it from
`develop` to `main`. Record the tested commit SHA, board/configuration,
date, 16/16 functional and 56/56 benchmark totals and overall PASS/FAIL.
The canonical runner creates `qualification.md`, OpenOCD/GDB logs, CSV
measurements and build output in the gitignored
`validation/stm32/<UTC>_<short-sha>/` directory. These files are for
diagnostics during that run; **no long-term archive or raw-log upload is
required**. The release summary is enough for the public record.

To repeat qualification for a released version, check out its immutable
version tag in a clean worktree, provide the physical STM32H755 target and
matching STM32CubeH7 setup, and execute:

```bash
git switch --detach X.Y.Z
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --clean-builds
```

The execution procedure is reproducible; cycle measurements may vary with
board/environment. A rerun is **new test evidence**, not recovered logs
from the historical run. Historical raw logs are not an offered artifact.

`scripts/package_stm32_qualification.sh` and
`scripts/finalize_release.sh` remain optional diagnostic helpers only.
Once the qualified source and root `VERSION` reach `main`, GitHub Actions
automatically tags, packages and publishes the software release.

The canonical future software assets are architecture-qualified:

```text
hardrt-posix-linux-amd64-X.Y.Z.tar.gz
hardrt-posix-linux-arm64-X.Y.Z.tar.gz
hardrt-cortexm-X.Y.Z.tar.gz
SHA256SUMS
```

The POSIX packages are built and tested natively on their respective Linux architectures before publication. There is no combined bundle artifact.

See [RELEASE_PROCESS.md](RELEASE_PROCESS.md) for the complete standardized release sequence.

## Common requirements

- ARM GNU bare-metal toolchain (`arm-none-eabi-*`)
- OpenOCD with ST-Link support
- `gdb-multiarch` or `arm-none-eabi-gdb`
- local STM32CubeH7 checkout supplied to the runner
- physical NUCLEO-H755ZI-Q connected through ST-Link

For release evidence, use clean tracked HardRT source and a clean recorded STM32CubeH7 checkout.

## Functional validation: 16 contracts

The board/OpenOCD probe is a prerequisite, not a functional feature. The current 0.6 development matrix runs **16 behavior contracts**. The published v0.5.x evidence remains the historical 13-contract matrix:

1. **C blinky**: task counters advance, no example error, both LEDs visibly toggle with distinguishable relative rates.
2. **C++ blinky**: same contract through the C++ API.
3. **Scheduler counter demo**: task-entry/post-sleep counters advance and no example error is recorded.
4. **Fixed-priority hardware preemption**: real TIM2 ISR wakes a blocked higher-priority task before interrupted lower-priority Thread mode continues.
5. **Global RR mixed-priority contract**: one global FIFO ignores task priority; ISR wake reports no immediate priority-based steal and the woken task joins the global tail.
6. **`PRIORITY_RR` retained-quantum preemption**: higher-priority preemption preserves interrupted-task queue precedence and unused quantum.
7. **Semaphore hardware contract**: counting/saturation behavior plus real ISR wake and scheduler-aware `need_switch`.
8. **Queue hardware contract**: FIFO/full/empty plus ISR send/receive wake paths, payload preservation and priority handoff.
9. **Mutex hardware contract**: ownership, blocking, direct handoff and immediate execution of a newly eligible higher-priority owner.
10. **Event flags hardware contract**: wait-all is completed incrementally by task and real TIM2 ISR producers; clear-on-exit removes matched bits; retained wait-any bits remain until explicitly cleared; ISR wake reports scheduler-aware `need_switch` and preempts when required.
11. **Task notification hardware contract**: pending data survives unrelated semaphore blocking; overwrite/no-overwrite/set-bits semantics are checked; a real TIM2 ISR notification wakes and preempts correctly; increment plus counting-take preserves and consumes the count correctly.
12. **External tick hardware contract**: SysTick disabled, periodic TIM2 drives `hrt_tick_from_isr()`, sleep/tick accounting is correct, and awakened higher-priority work preempts.
13. **Stable periodic delay hardware contract**: one persistent phase drives repeated five-tick releases while two ticks per period are consumed as task execution; exact-deadline behavior is on time; an intentional three-tick late call returns `HRT_DELAY_MISSED` with the expected lateness and does not sleep or rebase phase.
14. **Common IPC timeout hardware contract**: one external tick domain drives a producer-before-deadline semaphore success plus semaphore, queue receive/send, mutex, event, notification-wait and notification-take expiries; timed-out waiter membership is removed and notification operations recover after timeout.
15. **Bounded mutex priority inheritance hardware contract**: transitive donation, release ordering and handoff.
16. **BASEPRI critical-section contract**: unmasked/weaker/stricter/nested entry cases preserve the HardRT ceiling and exact pre-entry mask state.

Timing measurements are deliberately not counted as functional contracts.

### External tick startup rule

The application owns an external tick source. It must not begin routing periodic interrupts into HardRT before scheduler execution has started. The H755 validator configures TIM2 before scheduler start but enables the timer from the first dispatched application task.

## Hardware benchmark suite: 56 metrics / 43 images

Benchmark mode runs **43 build/flash images** producing **56 mandatory
benchmark metrics**. The 39-image v0.6 matrix remains historical. The v0.7 runner
adds four DWT images, preserving the earlier 38 independent measurements:

- 4 established scheduler/semaphore latency and switch measurements;
- 16 v0.5 event/notification signal measurements;
- 18 tick/sleeper scaling measurements;
- **14 synchronization/BASEPRI-mask/queue-copy metrics** from one diagnostic image.

Every image is rebuilt and flashed independently. The diagnostic image
enables `HARDRT_CORTEXM_CRIT_PROFILE` only for itself; the normal kernel
remains uninstrumented.

The synchronization image produces 14 result rows (semaphore take/give,
uncontended mutex lock/unlock, queue send/receive at 4/16/64/256/1024 bytes).
It passes only when the firmware reports PASS, all 14 metric IDs and sizes
are present and every row contains the configured number of valid samples.
Each row is an independent PASS/FAIL case in the complete qualification report.
The runner generates `sync_benchmark_gdb.log` and
`sync_benchmark_metrics.csv` for validation during each run; permanent
retention is unnecessary. Failure of the diagnostic image fails all 14
metrics rather than silently skipping them.

### Established latency and switch benchmarks

1. `event_to_task`
2. `sem_isr_ready`
3. `ready_to_task`
4. `scheduler_decision` / PendSV decomposition
5. `yield_switch` / same-priority task-to-task `hrt_yield()` handoff
6. `ready_selection` / isolated READY candidate selection, using a diagnostic-only scheduler hook profile
7. `sem_task_handoff` / task-context semaphore wake and higher-priority continuation
8. `mutex_pi_handoff` / contended priority-inheritance mutex direct handoff and waiter continuation

`event_to_task` is the historical semaphore-backed composite ISR-to-task benchmark. Its name predates the v0.5 event-flags API and is retained unchanged for historical comparison.

The scheduler diagnostic reports:

```text
pendsv_save
scheduler_decision
pendsv_restore
pendsv_software
pendsv_to_task
irq_tail_to_pendsv
derived_software_other_avg
derived_return_and_api_avg
```

These are engineering measurements, not WCET proofs.

The single qualification runner now regenerates `timing_metrics.csv` from its
raw GDB/benchmark output, stamped with the tested source SHA, measured clock
and sample counts. The exporter rejects malformed PASS records and is self-
tested in the STM32 cross-build CI. Historical raw logs need not be committed.


The new `irq_tail_to_pendsv` metric begins at the last timestamp in the TIM2
handler after the semaphore wake request and ends at diagnostic PendSV entry.
It includes the remainder of the ISR, exception return and interrupt
interference; it does **not** isolate architectural ISR exit or hardware
interrupt assertion-to-entry time. The `yield_switch` case runs two
same-priority peers with the external-tick configuration and does not start
TIM2, measuring the public yield-to-peer continuation path with DWT.
The first task-to-peer handoff is discarded as warm-up because it includes
first-dispatch/trampoline startup costs.


### v0.5 event/notification profiling: 16 images

- `event_isr_to_task`
- `notify_isr_to_task`
- `event_scan_none` with 1, 8, 16 and 32 registered waiters
- `event_scan_one` with 1, 8, 16 and 32 registered waiters
- `event_scan_all` with 1, 8, 16 and 32 registered waiters
- `notify_isr_no_wake`
- `notify_isr_wake`

These cases use direct DWT timestamps with `HARDRT_TIMING_PROFILE=none`; the production event/notification implementation is not instrumented internally.

The event scan cases validate actual waiter load and expected wake fan-out in addition to timing. The 32-waiter images rebuild HardRT with enough application slots for 32 real waiters plus the controller task.

### Tick/sleeper scaling matrix: 18 images

HardRT is rebuilt at application-task capacities 8, 16 and 32. Each capacity measures:

| Scenario | Worker state / expiry pattern |
|---|---|
| `none` | all worker slots occupied by non-sleeping blocked tasks |
| `one_sleep` | one long sleeper, remaining workers blocked |
| `all_sleep` | all workers sleeping beyond the sample window |
| `one_expiry` | one worker expires every tick |
| `simultaneous` | all workers expire together every tick |
| `staggered` | worker `i` sleeps `i+1` ticks |

This measures production `hrt_tick_from_isr()` behavior. The intrusive delta sleeper queue has bounded O(N) task-context insertion, O(1) no-expiry tick work and O(K) work for K expiries plus READY publication.

## Accepted development evidence

Earlier H755 runs established the scheduler/lifecycle and event/notification functional baselines before the complete 16-image signal timing matrix was integrated. Those runs remain useful historical development evidence but are not substitutes for release evidence generated from a frozen release-candidate source SHA.

## Human LED acceptance

The LED check is qualitative. PASS means both LEDs visibly toggle and their relative configured rates are distinguishable. Automated counters prove task progress; DWT benchmarks provide quantitative timing evidence.

## Result summary

The runner records:

- HardRT SHA and tracked source state
- STM32CubeH7 SHA/state
- board probe result
- functional `N/16 PASS`, failure and not-run counts
- benchmark `N/56 PASS`, failure and not-run counts
- established timing min/avg/max
- event/notification ISR and event-scan timing min/avg/max
- signal waiter count and expected/observed wake fan-out
- scheduler/PendSV breakdown
- tick/sleeper scenario/capacity/wake metadata
- synchronization masked-window and API-cycle min/avg/max per size/operation
- RR trace/quantum evidence
- raw build/OpenOCD/GDB log locations

A default full run is the only mode intended to become complete release evidence.

See [QUALIFICATION.md](QUALIFICATION.md), [RELEASE_PROCESS.md](RELEASE_PROCESS.md), [STATISTICS.md](STATISTICS.md), and [EVENTS_NOTIFICATIONS.md](EVENTS_NOTIFICATIONS.md).
