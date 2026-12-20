# HardRT Roadmap

HardRT is being developed toward a **small, explicitly qualified hard real-time RTOS for Cortex-M**, not merely a lightweight preemptive scheduler with real-time terminology.

The project therefore prefers statically bounded, analyzable and reproducible behavior over convenience that is difficult to reason about. Features and ports are valuable only when they preserve or strengthen that contract.

## Hard real-time direction

For explicitly supported Cortex-M configurations, the long-term qualification model requires:

- no dynamic allocation in kernel runtime paths;
- bounded kernel structures and explicitly bounded iteration counts;
- bounded critical sections with documented interrupt-priority assumptions;
- deterministic scheduler, wake, timeout and ISR semantics;
- bounded priority inversion for shared resources;
- periodic timing primitives suitable for schedulability analysis;
- defined execution-time and memory costs for kernel primitives;
- reproducible Cortex-M measurements tied to exact source, toolchain and hardware configuration;
- complete clock/cache/FPU/memory/IRQ metadata for timing evidence;
- clear separation between measured averages/maxima and analytical or configuration-specific upper bounds;
- no hard-real-time timing claim for the POSIX port, which remains a functional/scheduler-validation environment.

Hard real-time qualification is progressive. A release may establish deterministic semantics needed for later proof without claiming that every WCET or interference bound is already complete.

## Completed v0.5.x foundations

The v0.5 line established the scheduler, lifecycle and synchronization foundation needed before deeper timing guarantees are credible:

- static task/kernel core with no dynamic allocation in runtime paths;
- explicit `UNINITIALIZED -> INITIALIZED -> RUNNING` lifecycle;
- separate slot ownership and READY/RUNNING/SLEEP/BLOCKED/EXITED task state;
- intrusive bounded READY storage with duplicate protection;
- true global `HRT_SCHED_RR` and retained-quantum `HRT_SCHED_PRIORITY_RR`;
- static intrusive delta sleeper queue;
- scheduler-aware task/ISR wake decisions;
- application-task capacity separated from the private idle task;
- Cortex-M hard-float context preservation;
- BASEPRI-preserving critical sections and documented kernel-aware IRQ ceiling;
- internal and application-owned external tick paths;
- task-stack overlap and EXITED-slot reclamation safety;
- semaphores, owner-tracked mutexes and fixed-capacity message queues;
- 32-bit shared event flags and per-task 32-bit notifications;
- task/ISR event and notification producers;
- deterministic hosted stress/invariant coverage;
- STM32H755 physical functional and timing qualification infrastructure;
- installed CMake package and optional C++17 wrappers;
- explicit pre-1.0 compatibility/versioning policy.

v0.5.1 additionally replaced the hosted POSIX `ucontext` execution model with pthread-backed scheduler-controlled execution so CPU-bound hosted tasks can be asynchronously preempted while the common HardRT core remains authoritative for scheduling semantics.

The v0.5 physical qualification line reached **13 functional contracts + 38 benchmark images** on the NUCLEO-H755ZI-Q CM7 reference target.

### v0.5.1 release record

The 0.5.1 release is finalized and #82 is closed. Its historical qualification outcome and the later-discovered raw-evidence retention limitation are recorded explicitly in [QUALIFICATION_0_5_1.md](QUALIFICATION_0_5_1.md). Branch cleanup is manual operator housekeeping and is not part of release finalization.

## Release progression to 1.0

### 0.6.x — bounded synchronization and periodic timing

Release tracker: #91.

The objective is to close the most important semantic gaps that prevent useful bounded blocking and periodic-task analysis.

Primary work:

- common wrap-safe, statically bounded IPC timeout infrastructure (#68): **complete and merged** across semaphore, queue send/receive, mutex, events and notifications; hosted and physical H755 feature qualification passed;
- bounded mutex priority inversion (#89): **feature complete and merged**, using statically bounded transitive inheritance and ownership tracking; hosted and physical H755 feature qualification passed, while numerical timing/blocking characterization remains under #52/#53;
- absolute periodic timing through `hrt_delay_until()`, including deadline/tick-wrap and missed-release semantics (#90): implemented, hosted across all scheduler policies/internal+external tick, and physically qualified;
- critical-section characterization needed to qualify synchronization behavior (#53): uncontended semaphore/mutex and queue-size DWT baseline integrated as 14 mandatory hardware benchmark metrics; contended PI/timeout and interference characterization remain outstanding;
- queue-copy scaling measurement plus 0.6 guidance to prefer pointer/index queues for larger payloads; no universal item-size WCET is claimed (#53, supported by #52);
- initial periodic-release timing evidence tied to the new absolute timing primitive (#54);
- full hosted/cross-build regression and **unfiltered STM32H755 physical qualification (16 functional + 52 benchmark metrics over 39 images)** on the frozen 0.6 release candidate.

0.6 establishes the semantics required for deeper timing proof. It must not present measured maxima as universal WCET guarantees.

Explicitly deferred from the 0.6 critical path:

- robust/owner-death mutex recovery (#66);
- architecture-neutral public stack API cleanup (#76);
- public diagnostic namespace cleanup (#69);
- AVR/MSP430 and broader architecture ports (#77/#78);
- Raspberry Pi 5 hosted/bare-metal expansion (#79/#80);
- optional SVC/MPU privilege-boundary architecture (#87);
- the complete formal interference/WCET qualification matrix from #37/#48/#49-#54.

### 0.7.x — timing evidence and bounded timeout cancellation

The objective is to turn deterministic 0.5/0.6 semantics into reproducible
configuration-specific timing evidence and analytically bounded kernel
algorithms. The **0.7.0 release candidate** delivers O(1) arbitrary
timer cancellation, a larger 16-functional/56-benchmark H755 release
matrix, opt-in BASEPRI bracket/IRQ-interference and timed IPC/PI profiling.
The complete unfiltered 16-functional/56-benchmark H755 hardware
qualification **passed on 20 December 2026**, qualified source
`d8010f96c5d325dc2f8660de71fae3dfbfed9d8d`.

The first-release scope is **not** to claim a numeric universal WCET or
task response-time upper bound. An observed mean inclusive BASEPRI bracket
for a deliberately contended 32-waiter mutex-expiry batch exceeded 1 ms
at 64 MHz. This is a configuration/application constraint rather than
proof of a universal 1 ms kernel requirement. We will not redesign PI
before shipping the fully qualified 0.7.0 candidate solely to improve
that microbenchmark. Follow-up PI batching work is #123 under **0.8.x**.

Primary work:

- scheduler decision and context-switch decomposition (#50);
- true hardware event/ISR/task response decomposition (#51);
- IPC fast-path, contention and handoff timing depth (#52);
- complete critical-section and bounded-operation timing (#53);
- tick, deadline-expiry and periodic release-jitter characterization (#54);
- representative higher-priority task and IRQ interference matrices (#37/#51/#54);
- complete build/compiler/link, clock-tree, cache, FPU, memory-placement and IRQ-priority metadata (#37/#49);
- machine-readable timing output suitable for automated comparison (#37/#49);
- regression thresholds only after normal run-to-run variance is understood;
- convert measurements into explicit configuration-specific upper-bound models where the evidence and architecture permit it.

The target is not a single attractive latency number. The long-term
target is a timing model that tells an application engineer which
clock, memory, IRQ and task-set assumptions are required to reason about
worst-case response. **Unfinished items in this section remain open for
the 0.8+ qualification progression**, not hidden 0.7.0 release gates.
The v0.7.0 release gate is an exact-version, clean-source, unfiltered
16/56 H755 physical PASS plus green CI and accurately limited claims.

### 0.8.x — PI scalability, pre-1 API hardening and portability cleanup

The next line begins with the **batched mutex PI recomputation evaluation**
for many same-tick timeout expiries (#123), alongside unfinished
application-specific timing/interference bounds from #51–#54.
The objective also includes removing remaining pre-1 API/architecture
debt before the public contract is frozen.

Primary work:

- architecture-neutral task-stack storage contract (#76);
- namespace public diagnostic identifiers (#69);
- complete static-memory accounting for supported target profiles;
- optional stack canary/high-watermark diagnostics where they remain deterministic and zero-cost when disabled;
- static analysis and MISRA-oriented cleanup;
- installed API/header audit for collision, ABI and portability hazards;
- additional Cortex-M target/profile work where it strengthens the qualification model;
- first non-ARM portability work only when the common kernel contract is ready to benefit from it.

SVC/MPU-backed privilege separation remains an optional future direction under #87. SVC must not replace PendSV as the Cortex-M context-switch mechanism, and it is not required merely because other RTOSes use it.

### 0.9.x — frozen 1.0 release candidate

The objective is to stop changing fundamentals and prove the intended stable contract.

Primary work:

- freeze the 1.0 public C API and supported C++ wrapper contract;
- freeze the explicitly supported Cortex-M target/configuration profiles;
- close any remaining hard-real-time semantic gaps;
- run the complete functional, synchronization, timing and interference qualification matrix against exact frozen source;
- establish justified regression thresholds;
- verify complete static-memory accounting;
- package machine-readable and human-readable qualification evidence;
- audit every public hard-real-time claim against actual evidence;
- leave no known incompatibility or timing assumption hidden in implementation folklore.

### 1.0.0 — explicitly qualified HardRT contract

HardRT 1.0 means **qualified hard-real-time behavior for explicitly supported Cortex-M configurations**, not simply that enough features accumulated to justify a large version number.

For each supported configuration, HardRT should be able to state and support:

- deterministic scheduler and wake/preemption behavior;
- bounded kernel data structures and iteration counts;
- bounded synchronization and timeout semantics;
- bounded mutex-induced priority inversion;
- bounded critical sections with explicit interrupt-priority assumptions;
- periodic timing primitives suitable for schedulability analysis;
- defined execution-time and memory costs for kernel primitives;
- configuration-specific timing and latency bounds with clearly stated assumptions;
- reproducible qualification evidence tied to exact source, toolchain, hardware, clock, cache, FPU, memory placement and IRQ configuration;
- stable documented public API/ABI boundary for the supported 1.x contract.

The qualification umbrella is #48. Timing/evidence work is primarily tracked by #37 and #49-#54.

## Broader platform work

Platform expansion remains useful, but it is subordinate to the hard-real-time contract rather than a substitute for it.

Tracked candidates include:

- architecture-neutral stack prerequisite (#76);
- AVR/ATmega328P portability target (#77);
- constrained MSP430G2553 portability target (#78);
- Raspberry Pi 5 POSIX integration/soak target (#79);
- bare-metal AArch64/Raspberry Pi 5 feasibility investigation (#80);
- CM4<->CM7/AMP communication primitives;
- shared-memory mailbox facilities;
- additional Cortex-M production qualification profiles.

A new architecture compiling successfully is portability evidence. It is not automatically hard-real-time qualification evidence.

## Verification principles toward 1.0

Every release on the path to 1.0 should preserve these rules:

- functional behavior is tested independently of timing claims;
- Cortex-M physical evidence is tied to exact source and hardware configuration;
- POSIX remains a logic/scheduler validation port, not a timing oracle;
- measured averages, observed maxima and analytical/WCET bounds are labeled distinctly;
- changes that alter a bounded operation require the affected timing/resource evidence to be reconsidered;
- disabled diagnostics/instrumentation should remain zero-cost where that is part of their contract;
- release qualification is performed on frozen source and retained as reproducible evidence;
- temporary release branches are removed after release so `main` and `develop` remain the long-lived branches.

## 0.6 pre-release remediation

Issue #103 tracks root `VERSION`, guarded automatic tagging after a qualified
`develop -> main` PR, documentation alignment and source/build-input equivalence.
The full `beb069db` physical development campaign passed 16 functional and
52 benchmark metrics. This does not qualify the later corrected release-version
candidate; the complete physical gate must run on the final frozen SHA.

## 0.6 numerical blocking scope decision (2026-10-25)

Issue #91 explicitly accepts **bounded priority-inheritance semantics and a
conditional parameterized mutex blocking model** for 0.6, rather than
requiring a fabricated universal or configuration-less numeric WCET. The
implemented `B_mutex <= K*(H+D)` model is meaningful only where application
lock-ownership and unlock-to-dispatch maxima have been independently bounded.
Full 16/52 physical qualification of the frozen 0.6 release candidate remains
required. Contended PI, timeout expiry, IRQ interference and actual numerical
H755 task-set blocking bounds are moved to the 0.7 phase (#53/#52/#54).
