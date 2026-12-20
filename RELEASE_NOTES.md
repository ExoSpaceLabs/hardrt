# HardRT v0.7.0 Release Notes

HardRT 0.7.0 is a **pre-1.0 minor release** focused on bounded
Cortex-M kernel operation costs, timeout-queue scalability, and reproducible
STM32H755 timing characterization. It builds on the 0.6.0 deadline, mutex
priority-inheritance and periodic-release contracts.

**Hardware release qualification: PASS (20 December 2026).** The complete,
unfiltered NUCLEO-H755ZI-Q CM7 physical campaign on **frozen, clean
`develop` source `d8010f96c5d325dc2f8660de71fae3dfbfed9d8d`**
passed **16/16 functional contracts**, **56/56 mandatory benchmark
metrics**, board probe and Overall PASS, with zero failed or skipped cases.
This is the hardware-qualified **source** commit; the eventual `main` merge
and immutable release tag identify a potentially different commit whose
build inputs must remain equivalent. The separate 16-case/40-metric
development-only timing-gap campaign and historical 0.6 hardware results
are **not** release acceptance substitutes.

## Physical acceptance record (20 December 2026)

- Run ID: `20261220T141241Z_d8010f96`; UTC
  `2026-12-20T14:12:44+00:00` through `14:31:48+00:00`.
- Qualified exact HardRT SHA: `d8010f96c5d325dc2f8660de71fae3dfbfed9d8d`
  on `develop`, version `0.7.0`, **clean tracked source**.
- NUCLEO-H755ZI-Q **CM7 at 64 MHz**; board revision not recorded.
  Clean STM32CubeH7 SHA `f5c0b7a2b1f6eb26fde150f72edb2d7deb647066`;
  ARM GNU GCC 10.3.1 (2021.07); GDB 12.1; OpenOCD 0.11.0;
  CMake 3.22.1; Ubuntu 22.04 host.
- **Board probe PASS; 16/16 functional PASS; 56/56 benchmark PASS;
  0 failures; 0 skipped; Overall PASS.**
- Independent raw log review verified **59/59 flash/program verifications**,
  **59/59 GDB `RESULT: PASS` records**, and **76/76 machine-readable
  timing rows** consistent with their referenced raw GDB or synchronization
  CSV sources. The 76 exported entries include additional scheduler/PendSV
  decomposition and paired sync API/masked results: they are *not*
  additional mandatory benchmark cases. The opt-in sync benchmark contained
  14 complete metric IDs with 10,000 samples each.
- Source archive: `20261220T141241Z_d8010f96.zip`,
  SHA-256 `2375d2a5ed61cb8c304ddab7f0fa14a827a23525caf3066dd28533013e8615a9`.
  Complete raw evidence verified during review; this archive is an
  operator-supplied diagnostic record, not a required software release asset.
- **Non-blocking tool note:** OpenOCD target initialization repeatedly
  reports an STM32H7 DBGMCU register-read warning at `0x5C001004`.
  Despite these messages, every physical firmware flash verified and GDB
  test passed. These warnings do not justify claiming error-free OpenOCD
  initialization; see [release tracker #125](https://github.com/ExoSpaceLabs/hardrt/issues/125).

## Kernel changes

- Replaced arbitrary timeout-queue cancellation's linear search with private
  per-task predecessor links. Cancellation is **O(1)** in queue traversal
  work; delta-ordered timeout insertion remains **O(N)**. Equal-deadline
  ordering, successor delta accounting, ISR-safe serialization and timed IPC
  wake semantics are retained. The private queue costs one additional
  `uint8_t` per task slot, including the idle slot.
- Added deterministic hosted regression checks for timer list membership,
  middle/tail cancellation, exact surviving expiration deadlines and
  simultaneous timed mutex expiry with correct priority donation withdrawal.
- Maintained the statically bounded transitive mutex PI design, fixed-priority
  scheduling contract and no-heap kernel-runtime policy. The timeout-queue
  optimization does not imply a bound on application mutex holding time.

## Timing, qualification and tooling

- Expanded the mandatory STM32H755 hardware benchmark baseline from
  **52 to 56 metrics** (43 build/flash images). The additional scheduler,
  context-switch and handoff diagnostics are folded into the standard
  release-grade hardware runner, which must be invoked **without `--only`**.
- Added diagnostic-only IRQ interference, BASEPRI priority-ceiling,
  timed event mass-wake, adverse deadline ordering, and same-tick
  semaphore/mutex timeout-expiry measurements. The `--only rt-gaps`
  development campaign has **16 independently flashed cases and 40 measured
  metrics** at K/W=1,8,16,32; this is **separate from** and does not expand
  the required 16/56 release suite.
- Extended optional Cortex-M DWT profiling to record both
  inside-critical execution and a **pre-BASEPRI-raise through
  post-restore/barrier bracket**. The bracket includes instrumentation and
  potentially post-restore delay. Optional PI profiling measures individual
  priority-propagation donation and withdrawal calls. The normal kernel
  library builds with these diagnostics **disabled**.
- Fail-closed CSV/GDB evidence extraction, fixed-source audit of Cortex-M
  critical entry sites, hosted UBSan/signal stress and ARM cross-build
  checks support reproduction and detection of incomplete test records.

## Timing limits and deployment considerations

This release does **not** certify universal worst-case execution time (WCET),
interrupt masking time, application task response or schedulability.
Measurements are workload/configuration-specific observations, not analytical
upper bounds. Hardware IRQ assertion-to-handler time and all PendSV assembly
masking components are not completely covered by the new DWT bracket.
The conditional mutex blocking-budget model still requires independently
justified application hold-time `H`, dispatch `D`, scheduler and interference
assumptions; global round-robin remains outside the priority-inheritance
blocking guarantee.

An intentionally high-contention diagnostic with **32 timed mutex waiters
expiring on one tick** at **64 MHz** measured an **average** instrumented
BASEPRI raise/restore bracket of **78,599 cycles (1,228.11 µs)**.
This exceeds a nominal 1 ms tick interval *for that benchmark setup*,
not for every application. Core frequency, memory/cache/flash placement,
IRQ workload, mutex use and actual application scheduling budgets all matter.
A faster clock may help but does not itself establish a worst-case bound.
Integrators must size task and contention capacity to their required
latency budget.

Further PI recomputation/batching optimization is intentionally deferred
to **0.8.x** ([#123](https://github.com/ExoSpaceLabs/hardrt/issues/123)).
Ongoing system-specific response-time evidence remains tracked in
[#51](https://github.com/ExoSpaceLabs/hardrt/issues/51),
[#52](https://github.com/ExoSpaceLabs/hardrt/issues/52),
[#53](https://github.com/ExoSpaceLabs/hardrt/issues/53) and
[#54](https://github.com/ExoSpaceLabs/hardrt/issues/54).
These open issues do not negate the boundedness of source algorithms but
prevent stronger unqualified timing claims.

## Compatibility and release procedure

The canonical installed CMake package/targets remain `HardRT`,
`HardRT::hardrt`, and optional `HardRT::hardrtpp`; new consumers should
use `find_package(HardRT 0.7 REQUIRED)`. Public C API and major
synchronization behavior are intended to remain compatible with the 0.6
source line. As with all pre-1.0 **minor** releases, binary/layout
compatibility with 0.6.x is **not guaranteed**. Rebuild consumers against
the matching headers and library.

Software publication is permitted **only after** the now-accepted
full physical H755 16/56 qualification, green exact-source CI and a
qualified-input-equivalent, explicitly reviewed `develop`→`main` merge.
The guarded `0.7.0` tag, native amd64/arm64 and Cortex-M packages,
checksums and GitHub Release are generated automatically after successful
same-commit `main` CI. A published tag is never moved.

---

# HardRT v0.6.0 Release Notes

HardRT 0.6.0 is a pre-1.0 minor release focused on statically bounded
synchronization and phase-stable timing. The final NUCLEO-H755ZI-Q CM7
qualification passed on source `bf903a50b984572a04e1c201b79ecac4f0d58b6e`
(16/16 functional contracts, 52/52 benchmark metrics). The immutable `0.6.0`
tag identifies release commit `ee82ec28083b3b1f292139629aa89c84e30ad9dd`.

## Added and changed

- Shared finite IPC wait engine using wrap-safe absolute `hrt_tick_t` deadlines:
  `hrt_sem_take_until()`, queue send/receive, `hrt_mutex_lock_until()`,
  event and notification wait/take variants.
- One intrusive bounded deadline/sleep queue, deterministic producer-wake
  versus timeout-expiry serialization, no heap/timer worker and no global
  per-tick scan of all task control blocks.
- Bounded transitive mutex priority inheritance for fixed-priority and
  priority-RR policies; bounded held-mutex capacity, cycle rejection, FIFO
  ownership handoff and donation withdrawal after timeout.
- `hrt_delay_until()` for nominal-period phase preservation, wrap-safe
  absolute deadlines and visible late releases.
- 14 DWT semaphore/mutex/queue-copy diagnostic timing metrics, integrated into
  the required full 16-functional / 52-metric STM32H755 qualification runner.
- Root `VERSION` source of truth and guarded automatic tagging after a
  successful qualified `develop -> main` promotion. Non-v release tags
  retain existing convention.

## Compatibility and limitations

0.6.0 is a **minor release before 1.0**: public C/C++ consumers must rebuild
against matching headers and libraries; no ABI compatibility with 0.5.x is
claimed. `find_package(HardRT 0.6 REQUIRED)` selects the 0.6 minor line.

Priority inheritance does not create a blocking bound in global RR mode.
Numerical mutex blocking/IRQ-interference/WCET bounds are **not** established.
Issue #91 approves the conditional finite mutex blocking-budget model for
0.6; fully evidenced application-specific H755 numerical bounds, contended
handoff and interference characterization remain for 0.7 (#53/#52/#54).
A conditional calculator is included in `scripts/mutex_blocking_bound.py`,
but its inputs require independent application proof.
Queue `memcpy()` still runs inside the critical section, so callers must
bound item size for their latency budget; pointer/index queues are recommended
for larger payloads. Owner-death recovery is not provided. SVC/MPU isolation
is not enabled; PendSV remains the Cortex-M context switch mechanism.
The POSIX port is functional validation, not timing qualification.

## Qualification and publication

Release acceptance requires clean, frozen `develop` and complete physical
NUCLEO-H755ZI-Q CM7 probe, **16/16 functional PASS, 52/52 benchmark metrics
PASS across 39 images**, retained raw OpenOCD/GDB/CSV evidence, successful
hosted/installed-consumer/Cortex-M CI and an explicit qualified-input
equivalence check between the hardware source SHA and the tagged `main`
merge commit. An earlier passing development baseline `beb069db` does not
substitute for retesting the final versioned candidate.

A successful authorized `main` CI run creates `0.6.0` automatically and
stages a **draft** release; operator review and hardware evidence attachment
precede public publication.

---

# HardRT v0.5.1 Release Notes

HardRT v0.5.1 is a corrective patch for the hosted POSIX execution backend. The published v0.5.0 tag remains immutable. The patch completes the POSIX preemption work that was intended for v0.5.0 without changing the public C/C++ API, public synchronization-object layouts, or Cortex-M scheduling policy.

## Corrected

### Hosted POSIX preemption

The POSIX backend no longer uses `ucontext`. Each live HardRT application task executes in a pthread while the thread running `hrt_start()` remains the hosted scheduler/controller.

A monotonic timer pthread requests internal ticks. Targeted POSIX signals asynchronously park/resume the currently selected application pthread so a CPU-bound task that never calls a HardRT API cannot indefinitely prevent a scheduler-selected task from executing.

The common HardRT core remains authoritative for:

- READY/RUNNING/BLOCKED/SLEEP/EXITED state;
- priority and round-robin policy;
- wake/preemption decisions;
- sleeper/timeslice accounting;
- task lifecycle and slot ownership.

The hosted port performs execution transfer only; it does not duplicate scheduling policy.

### Tick serialization

`hrt_tick_from_isr()` now enters the existing port critical-section contract before it mutates common tick/scheduler state. This permits an application-owned external tick on the hosted POSIX port to serialize correctly with the scheduler/controller and task-side kernel paths.

On Cortex-M this nests through the existing BASEPRI-preserving critical-section implementation. It does not change the documented kernel-aware ISR priority ceiling or make higher-priority IRQs eligible to call HardRT APIs.

### Hosted regression coverage

The POSIX suite now contains an explicit asynchronous-preemption regression: a low-priority task spins indefinitely without entering a HardRT API while a higher-priority sleeping task must wake and execute. This directly covers the failure mode of the former cooperative hosted execution model.

## Package and build changes

- Project/package version is `0.5.1`.
- POSIX builds resolve CMake's `Threads` package.
- `HardRT::hardrt` exports `Threads::Threads` transitively for source-tree and installed-package consumers.
- Installed `HardRTConfig.cmake` resolves the Threads dependency before importing HardRT targets.
- The hosted POSIX port is documented and validated as a pthread-capable Linux environment rather than a generic timing model for all POSIX systems.
- A permanent `.github/workflows/release.yml` workflow now owns tag-driven release publication.
- Release builds validate `X.Y.Z` tag/version alignment and require `main`, `develop`, and the tag SHA to agree.
- Release publication builds POSIX and Cortex-M install trees, validates an installed POSIX consumer, creates reproducible archives, generates `SHA256SUMS`, extracts the matching section from `RELEASE_NOTES.md`, retains an Actions artifact, and publishes the GitHub Release.
- Linux CI still validates tag package assembly but no longer publishes release assets itself.

A consumer remains:

```cmake
find_package(HardRT 0.5 REQUIRED)
add_executable(app main.c)
target_link_libraries(app PRIVATE HardRT::hardrt)
```

No consumer-side pthread workaround is required.

## Compatibility

v0.5.1 is intended to be source/API and ABI compatible with v0.5.0 at the HardRT public interface:

- public C/C++ function signatures are unchanged;
- public synchronization-object layouts are unchanged;
- scheduler behavior documented for v0.5.0 remains the common-core contract;
- Cortex-M task-stack and context-switch semantics are unchanged.

Hosted POSIX runtime behavior is deliberately corrected. Code that depended on a CPU-bound hosted task retaining execution until it voluntarily entered HardRT was depending on a defect rather than a supported scheduler contract.

### Hosted stack semantics

The application-owned `stack_words` pointer and `n_words` count supplied to `hrt_create_task()` remain part of HardRT's task-lifetime and live-stack-overlap contract. On POSIX that storage is no longer the native execution stack: the pthread implementation owns a separate host stack. Native Cortex-M task stacks continue to use the application-provided storage directly.

### Process-level signal ownership

The v0.5.1 hosted backend currently reserves process-wide:

- `SIGALRM` for asynchronous task preemption/parking;
- `SIGUSR2` for hosted wake/resume handling.

Applications embedding the POSIX backend must not install incompatible handlers or use those signals for unrelated process-level protocols while HardRT is active. Configurable signal selection and handler restoration are follow-up host-integration improvements, not additions to the v0.5.1 public API.

### Host resource model

The hosted implementation consumes one pthread per live application task, the scheduler/controller thread that called `hrt_start()`, and one additional timer pthread when HardRT owns the internal tick. These resources are host-port implementation details and do not alter the static kernel storage or Cortex-M memory model.

## Validation gate

The v0.5.1 release is gated on:

- POSIX C/C++ builds across the supported Linux matrix;
- the complete hosted runtime suite, including asynchronous CPU-bound preemption;
- strict-warning + UBSan validation;
- installed CMake consumer validation with transitive thread linkage;
- bundled POSIX examples;
- null and Cortex-M contract builds;
- STM32H755 cross-build validation;
- documentation/API compile probes and Doxygen;
- a fresh full STM32H755 physical qualification run from the frozen release-candidate `develop` source.

The physical gate uses the canonical unfiltered runner:

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --clean-builds
```

Release evidence requires board/OpenOCD probe PASS, 13/13 functional PASS, 38/38 benchmark PASS, and Overall PASS. The commit that generates that evidence is the hardware-qualified source SHA. Normally that SHA is promoted/tagged unchanged. A later release commit is permitted only for release automation/documentation, must pass `scripts/check_release_qualification_diff.py <qualified-sha> <release-sha>`, and must retain green hosted/cross-build/documentation CI. Any target/build-affecting post-qualification change requires a new full STM32H755 hardware run.

The existing v0.5.0 physical STM32 timing campaign remains historical evidence. It is not reinterpreted or reused as v0.5.1 physical qualification.

---

# HardRT v0.5.0 Release Notes

HardRT v0.5.0 is a pre-1.0 minor release focused on scheduler/lifecycle correctness, deterministic wake behavior, Cortex-M qualification, and the new event-flag/task-notification synchronization surface.

## Added

- Statically allocated 32-bit event flags with wait-any, wait-all, retained-bit, and clear-on-exit semantics.
- Event task-context and ISR set/clear operations with bounded waiter inspection.
- One private 32-bit notification value plus pending/wait state per application task.
- Notification set-bits, overwrite, no-overwrite, and saturating increment actions.
- Notification wait/take operations and ISR producer support.
- Allocation-free C++17 `EventFlags`, `TaskNotification`, and typed `NotifyAction` wrappers.
- C and C++ event/notification examples.
- Explicit public lifecycle/configuration status handling.
- Runtime task creation with safe EXITED-slot reclamation and live-stack overlap rejection.
- Static intrusive READY and sleeper structures with explicit task/slot-state invariants.
- STM32H755 event/notification functional validation and DWT timing/profiling cases.
- Deterministic hosted event/notification stress coverage under priority, global RR, and priority-RR policies.
- Documentation compile/link-drift checks, repository-wide tracked-Markdown link/path validation, and Doxygen CI.
- Explicit pre-1.0 compatibility/versioning policy in `docs/COMPATIBILITY.md`.

## Changed

### Global round-robin

`HRT_SCHED_RR` is now true global round-robin. All READY application tasks participate in one FIFO regardless of priority value. A newly awakened task joins the tail and does not steal the running task's unused quantum.

### `hrt_sleep(0)`

`hrt_sleep(0)` is now an immediate scheduling point. It does not enter SLEEP, join the sleeper queue, or wait for a tick. Use positive durations when an actual delay is required.

### Wake and ISR semantics

`need_switch` is scheduler-aware. Waking a waiter does not automatically imply immediate preemption. Under priority-based policies, the woken task must outrank the current task; global RR preserves the current task's queue/quantum semantics.

ISR producers pend a context switch through the port mechanism rather than executing a task directly from the ISR.

### Lifecycle and task state

- Kernel lifecycle is explicitly `UNINITIALIZED -> INITIALIZED -> RUNNING`.
- Invalid repeated initialization/start requests are rejected.
- RUNNING is distinct from READY.
- TCB-slot ownership is distinct from task execution state.
- A returned/deleted task enters EXITED and may later have its slot reclaimed.
- Live task stacks may not overlap.
- Runtime task creation is supported after scheduler start and participates at the next scheduling point.
- Task-control and blocking semaphore/queue calls now validate that a current RUNNING application task exists even in non-debug builds; rejected no-current/non-running calls do not consume semaphore tokens or modify queue contents.

### Cortex-M contract

The Cortex-M port now has explicit/validated behavior for:

- FPU context preservation on the supported hard-float path;
- BASEPRI-preserving nested critical sections;
- external-tick ownership/startup;
- PendSV scheduler/context transitions;
- semaphore, queue, event, and notification ISR wake paths.

### CMake package matching

The generated package-version file now uses `SameMinorVersion` for the pre-1.0 line. A v0.5.x package may satisfy a compatible v0.5 request, but v0.5.0 will not silently satisfy a consumer that requested HardRT 0.4.x. This matches the documented policy that pre-1.0 minor releases may intentionally change source behavior or public layouts.

## Event-flag semantics

- Public bit width is `uint32_t`.
- A zero wait mask is invalid.
- Wait-any is the default; wait-all requires every requested bit.
- When one update satisfies multiple waiters, all are evaluated against the same post-set snapshot.
- Clear-on-exit is applied only after that common scan; one waiter cannot hide a bit from another waiter already satisfied by the same update.
- Waiter publication order is FIFO; the active scheduler policy determines execution order.
- Event-set work is bounded by configured application-task capacity.

## Task-notification semantics

- Notifications are per-task and require no separate synchronization object.
- A notification sent before the target waits remains pending.
- A notification wakes only a task blocked specifically on its notification; it does not wake unrelated semaphore/queue/mutex/event/sleep blocking.
- Increment saturates at `UINT32_MAX`.
- Idle, unused, invalid, and EXITED targets are rejected.
- Producer work is O(1).

## Migration from v0.4.0

Applications moving from v0.4.0 should review these behavior changes:

1. Code that relied on priority-sensitive `HRT_SCHED_RR` ordering must be updated for one global FIFO.
2. Code that used `hrt_sleep(0)` as a one-tick delay must use a positive delay instead.
3. ISR code must interpret `need_switch` as a scheduler decision rather than simply “a waiter woke”.
4. Initialization/start failures now have an explicit public status contract.
5. Applications must not reuse or partially overlap a live task stack.
6. A task must still release owned mutexes before return/deletion; automatic mutex owner-death recovery is not provided in v0.5.0.
7. Consumers should rebuild HardRT and application objects together because public concrete synchronization-object layouts are not ABI-stable across pre-1.0 minor releases.
8. CMake consumers pinned to the 0.4 minor line must explicitly migrate their package requirement to 0.5 after reviewing these changes.

## Compatibility

v0.5.0 does **not** claim ABI compatibility with v0.4.0. Source, behavioral, ABI, and CMake-package compatibility are defined separately in `docs/COMPATIBILITY.md`.

Canonical package targets remain:

```cmake
HardRT::hardrt
HardRT::hardrtpp
```

The second target is present when the optional C++ wrapper is enabled.

## Validation

Hosted CI covers Linux/POSIX behavior, strict-warning + UBSan signal stress, C/C++ examples, installed-package consumers, documentation-originated API compile probes, Doxygen generation, Cortex-M cross-builds, and STM32H755 validation firmware cross-builds.

The release-grade physical gate uses exactly one command on a NUCLEO-H755ZI-Q CM7 target:

```bash
./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --clean-builds
```

The v0.5 matrix contains 13 functional contracts and 38 benchmark images, including event/notification ISR-to-task latency, notification producer costs, and event waiter-scan scaling at 1, 8, 16, and 32 registered waiters.

Timing results are configuration-specific engineering measurements. Measured maxima are not universal WCET proofs.

## Deferred beyond v0.5.0

- Generic IPC timeout variants.
- Mutex priority inheritance/ceiling and owner-death recovery.
- Full analytical critical-section/WCET bounds and richer interference matrices.
- Queue-copy scaling bounds suitable for a formal hard-real-time profile.
- Tickless idle and high-resolution timer facilities.
