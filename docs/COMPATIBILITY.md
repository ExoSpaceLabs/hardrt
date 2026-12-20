# Compatibility and versioning policy

HardRT follows semantic-versioning conventions for release numbering, with explicit pre-1.0 limits on compatibility guarantees.

## Pre-1.0 policy

HardRT releases before 1.0.0 may change public source behavior and concrete public object layouts when a minor release introduces or corrects a documented contract. Those changes must be recorded in release and migration notes.

The project distinguishes four compatibility categories:

- **Source/API compatibility**: existing source continues to compile against the new public headers without changes.
- **Behavioral compatibility**: existing calls retain the same documented runtime semantics.
- **ABI compatibility**: already compiled objects remain binary-compatible with a newer HardRT library.
- **Package compatibility**: supported CMake package and target names remain consumable in the documented way.

These categories are not interchangeable. A source-compatible change can still alter a concrete C structure and therefore break ABI compatibility.

## Patch releases

For `0.x.Y` patch releases, HardRT should not intentionally break documented source/API or behavioral contracts. Fixes may still expose applications that depended on undocumented behavior. Public concrete structure layouts should not be changed in a patch release unless required to correct a serious defect and the release notes explicitly call out the resulting ABI impact.

## Minor releases

For `0.X.0` minor releases, HardRT may make intentional source, behavioral, or public-layout changes when needed to improve the pre-1.0 API. Such changes require migration guidance in the release notes.

ABI compatibility is **not guaranteed across pre-1.0 minor releases**. Public synchronization objects are concrete C structures, so applications should rebuild their code and HardRT together when moving between minor release lines unless a particular release explicitly provides stronger ABI evidence.

## Stable package surface

The installed CMake package name and canonical targets are intended to remain stable:

```cmake
find_package(HardRT 0.6 REQUIRED)
target_link_libraries(app PRIVATE HardRT::hardrt)
```

When C++ wrappers are enabled, `HardRT::hardrtpp` is the canonical C++ target. If these package names ever change, a documented migration path is required.

For pre-1.0 releases, HardRT's generated CMake version file uses `SameMinorVersion`. This intentionally prevents a new minor release from silently satisfying a dependency written for an older minor line whose source or behavior may have changed. Patch releases within the same minor line may satisfy the requested package version according to CMake's normal version rules.

Package resolution is therefore deliberately narrower than the stability of the canonical target names. A stable target name does not imply source, behavioral, or ABI compatibility across `0.X` minor lines.

Kernel/port-private headers are not part of the compatibility surface and are not installed.

## v0.5.0 compatibility boundary

v0.5.0 is a pre-1.0 minor release and intentionally changes behavior relative to v0.4.0. Important migration points include:

- `HRT_SCHED_RR` is true global, priority-independent round-robin.
- `hrt_sleep(0)` is an immediate scheduling point rather than a one-tick sleep.
- ISR wake `need_switch` is scheduler-aware rather than merely reporting that a waiter was awakened.
- lifecycle/configuration validation is explicit and returns public status codes.
- RUNNING, READY, EXITED, and TCB-slot ownership are distinct kernel concepts; EXITED slots can be reclaimed safely.
- live task-stack overlap is rejected.
- event flags and per-task notifications add new public synchronization state and extend private TCB storage.
- kernel/port implementation headers are outside the installed public API.
- CMake package version matching is restricted to the `0.5.x` minor line; a consumer requiring `0.4.x` must migrate explicitly rather than accepting v0.5.0 implicitly.

No ABI-compatibility claim is made between v0.4.0 and v0.5.0. Consumers should rebuild against the v0.5.0 headers and library together.

## v0.5.1 corrective patch boundary

v0.5.1 corrects the hosted POSIX execution backend that was intended for v0.5.0 but did not ship in that release. The published v0.5.0 tag remains immutable.

The correction is intentionally below the public C/C++ API boundary:

- public function signatures and public object layouts are unchanged from v0.5.0;
- scheduler policy, READY ordering, blocking semantics, wake decisions, and task lifecycle remain owned by the common core;
- the POSIX backend replaces `ucontext` execution with one pthread per application task and, when HardRT owns the internal tick, one hosted timer pthread;
- CPU-bound hosted tasks can now be asynchronously parked so a scheduler-selected task can run without requiring the interrupted task to call a HardRT API first;
- the application-provided HardRT task-stack buffer remains part of the public task-creation/lifetime contract, but on POSIX it is not the native pthread execution stack. The host pthread stack is separately allocated by the pthread implementation and is configured to at least the port's host minimum;
- POSIX builds now export the platform thread dependency through `HardRT::hardrt`; installed CMake consumers do not need to add `Threads::Threads` themselves.

Accordingly, v0.5.1 is intended to remain source/API and ABI compatible with v0.5.0 at the HardRT public interface. The hosted POSIX runtime behavior is deliberately corrected: code that relied on a CPU-bound task preventing scheduler progress was relying on a defect, not a supported contract.

### Hosted POSIX process-level constraints

The hosted backend is a Linux functional/scheduler validation port, not a hard-real-time target. It currently reserves process-wide `SIGALRM` for task preemption and `SIGUSR2` for task/timer wake-resume handling. Applications embedding the POSIX port must not independently install incompatible handlers or use those signals for unrelated process-level protocols while HardRT is active.

The pthread backend also consumes host resources proportional to configured live tasks: one pthread per live application task, plus the scheduler/controller thread and, for an internal tick source, one timer pthread. These host resources are implementation details and are not part of the Cortex-M memory model.

## v0.6.0 candidate compatibility boundary

0.6.0 adds a common finite absolute-tick IPC wait result/deadline API,
`hrt_delay_until()` stable-phase timing, and statically bounded transitive
mutex priority inheritance. The PI design adds private TCB ownership/effective
priority state. Public synchronization structures remain concrete; do **not**
assume ABI equivalence with 0.5.x. Rebuild the kernel and application together
against the same 0.6 headers, and use `find_package(HardRT 0.6 REQUIRED)`.
Global RR remains priority-independent and has no PI inversion bound.

The versioned CMake package name and exported target names are retained.
The `VERSION` file is the sole source for CMake project, generated header,
software asset version, and non-v-prefixed tag naming.

## v0.7.0 candidate compatibility boundary

0.7.0 retains the 0.6 shared finite-timeout, priority-inheritance and
phase-preserving periodic APIs. The global intrusive delta timeout queue now
tracks a **private predecessor byte per task slot** so satisfying or
cancelling an arbitrary timed wait is O(1) in timer-queue traversal work,
rather than O(N). Sorted insertion is still O(N), and all critical-section
state transitions preserve their existing task/IRQ serialization policy.

This is an internal representation and diagnostic expansion. The
`HARDRT_CORTEXM_CRIT_PROFILE` and private PI DWT probes are
**opt-in** build instrumentation, disabled for release/default libraries.
Additional sample-based measurements do not establish numerical WCET or a
complete hardware interrupt-response bound.

The public package and target names remain unchanged. As with other
pre-1.0 minor releases, **do not assume precompiled 0.6 objects remain
binary-compatible**; rebuild all application sources against the matching
0.7 headers and library. Use `find_package(HardRT 0.7 REQUIRED)`.

The 32-simultaneous-mutex-expiry measurement at 64 MHz is a documented
configuration-sensitive timing warning, not a new one-millisecond API
guarantee. PI recalculation scalability changes are deferred to
[#123](https://github.com/ExoSpaceLabs/hardrt/issues/123)
for the next development line.

## 1.0 intent

The 1.0 release will define a stronger stable public API boundary. Any ABI guarantee for concrete public C structures will be stated separately and supported by suitable evidence rather than inferred from the version number alone.
