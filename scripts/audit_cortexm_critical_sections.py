#!/usr/bin/env python3
"""Fail-closed source inventory and structural cost envelopes for Cortex-M HardRT.

Only source-level traversal limits are derived. Neither this script nor its
output establishes a cycle bound, WCET, application mutex tenure or IRQ arrival
rate. The enter() inventory is intentionally pinned to reviewed function names.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
# Counts are per enclosing C function, not per successful runtime execution.
# A changed entry site must be reviewed before this inventory is updated.
EXPECTED_SITES: dict[str, dict[str, int]] = {
    "src/core/hardrt_core.c": {
        "hrt_sleep": 1,
        "hrt_delay_until": 2,
        "hrt_task_delete": 1,
        "hrt_set_policy": 1,
    },
    "src/core/hardrt_lifecycle.c": {"hrt_create_task": 1},
    "src/core/hardrt_sched.c": {"hrt_tick_from_isr": 1},
    "src/core/hardrt_sem.c": {
        "hrt_sem_try_take": 1,
        "hrt_sem_take": 1,
        "hrt_sem_take_until": 2,
        "_give_common": 1,
    },
    "src/core/hardrt_mutex.c": {
        "hrt_mutex_try_lock": 1,
        "hrt_mutex_lock": 1,
        "hrt_mutex_lock_until": 2,
        "hrt_mutex_unlock": 1,
    },
    "src/core/hardrt_queue.c": {
        "hrt_queue_try_send": 1,
        "hrt_queue_try_send_from_isr": 1,
        "hrt_queue_send": 1,
        "hrt_queue_send_until": 2,
        "hrt_queue_try_recv": 1,
        "hrt_queue_try_recv_from_isr": 1,
        "hrt_queue_recv": 1,
        "hrt_queue_recv_until": 2,
    },
    "src/core/hardrt_event.c": {
        "hrt_event_get": 1,
        "event_set_common": 1,
        "hrt_event_clear": 1,
        "hrt_event_wait": 2,
        "hrt_event_wait_until": 2,
        "hrt__test_event_register_waiter": 1,
    },
    "src/core/hardrt_notify.c": {
        "notify_common": 1,
        "hrt_task_notify_wait": 2,
        "hrt_task_notify_wait_until": 2,
        "hrt_task_notify_take": 1,
        "hrt_task_notify_take_until": 2,
    },
}
ENTRY = re.compile(r"^[ \t]*hrt_port_crit_enter\(\);", re.M)
FUNCTION = re.compile(
    r"^[ \t]*(?:(?:static|inline)\s+)*"
    r"(?:int|void|uint32_t|uint8_t|hrt_wait_result_t|hrt_delay_result_t|"
    r"hrt_event_bits_t|hrt_policy_t|hrt_tick_t)\s+"
    r"([A-Za-z_][A-Za-z_0-9]*)\s*\([^;{}]*\)\s*\{",
    re.M,
)
# These are reviewed semantic anchors, NOT proof that the loops are correct.
REQUIRED_PATTERNS: dict[str, tuple[str, ...]] = {
    "src/core/hardrt_queue.c": (
        r"memcpy\(&q->buf\[",
        r"memcpy\(out, &q->buf\[",
        r"static int _wq_remove\(",
        r"hrt__wait_timeout_arm_locked\(",
    ),
    "src/core/hardrt_event.c": (
        r"for \(uint8_t read = 0u; read < count; \+\+read\)",
        r"hrt__wait_satisfied_locked\(",
        r"static int unregister_waiter_locked\(",
    ),
    "src/core/hardrt_mutex.c": (
        r"static void propagate_locked\(",
        r"depth < HARDRT_APP_MAX_TASKS",
        r"t->held_mutex_count",
        r"m->count_wait",
        r"static int timeout_cancel\(",
    ),
    "src/core/hardrt_core.c": (
        r"static void sleepq_insert\(",
        r"static int sleepq_remove\(",
        r"g_sleep_prev\[task_id\] = prev;",
        r"g_sleep_prev\[next\] = prev;",
        r"g_sleep_prev\[g_sleep_head\] = HRT_SLEEP_NONE;",
        r"const hrt_wait_cancel_fn_t cancel_fn = g_wait_cancel\[id\]",
        r"while \(g_sleep_head != HRT_SLEEP_NONE",
        r"static uint8_t ready_snapshot\(",
    ),
    "src/port/cortex_m/port_cortexm.c": (
        r"msr BASEPRI_MAX",
        r"g_cs_nest",
        r"g_basepri_prev",
        r"g_bench_cs_start = HRT_DWT_CYCCNT",
        r"const uint32_t masked_end = HRT_DWT_CYCCNT",
        r"g_bench_cs_bracket_start = HRT_DWT_CYCCNT",
        r"const uint32_t bracket_end = HRT_DWT_CYCCNT",
        r"hrt__bench_cs_last_restored_basepri = _get_BASEPRI\(\)",
    ),
    "src/port/cortex_m/hrt_pendsv_handler.s": (
        r"msr\s+BASEPRI_MAX",
        r"msr\s+BASEPRI",
        r"bl\s+hrt__schedule",
    ),
    "src/core/hardrt_sched.c": (
        r"void hrt_tick_from_isr\(",
        r"hrt__sleep_tick\(",
    ),
}
STATUS = "STRUCTURAL_ONLY_NOT_WCET"

class InventoryError(ValueError):
    pass


def source_sites(source: str) -> list[tuple[str, int]]:
    """Locate enter() calls, assigning each to its closest C definition."""
    functions = [(m.start(), m.group(1)) for m in FUNCTION.finditer(source)]
    sites = []
    for match in ENTRY.finditer(source):
        enclosing = [name for offset, name in functions if offset < match.start()]
        if not enclosing:
            raise InventoryError("unassociated hrt_port_crit_enter() call")
        lineno = source.count("\n", 0, match.start()) + 1
        sites.append((enclosing[-1], lineno))
    return sites


def audit(root: Path = ROOT) -> dict[str, object]:
    unexpected = []
    known = set(EXPECTED_SITES)
    for folder in ("src/core", "src/port/cortex_m"):
        for file in sorted((root / folder).glob("*.c")):
            rel = file.relative_to(root).as_posix()
            if rel not in known and ENTRY.search(file.read_text(encoding="utf-8")):
                unexpected.append(rel)
    if unexpected:
        raise InventoryError("new critical-section caller files: " + ", ".join(unexpected))

    inventory: dict[str, list[dict[str, object]]] = {}
    for rel, expected in EXPECTED_SITES.items():
        path = root / rel
        actual = source_sites(path.read_text(encoding="utf-8"))
        counts = Counter(name for name, _ in actual)
        if counts != Counter(expected):
            raise InventoryError(
                f"{rel}: audited enter() callsites changed; "
                f"expected {dict(sorted(expected.items()))}, "
                f"found {dict(sorted(counts.items()))}"
            )
        inventory[rel] = [
            {"function": name, "line": line} for name, line in actual
        ]
    for rel, patterns in REQUIRED_PATTERNS.items():
        source = (root / rel).read_text(encoding="utf-8")
        for pattern in patterns:
            if re.search(pattern, source, re.M) is None:
                raise InventoryError(
                    f"{rel}: timing-sensitive structural anchor missing: {pattern}"
                )
    # O(1) cancellation is a deliberate kernel property. Catch accidental
    # reintroduction of scans into the isolated unlink helper.
    core = (root / "src/core/hardrt_core.c").read_text(encoding="utf-8")
    unlink = core.split("static int sleepq_remove(", 1)[1].split(
        "static void timer_clear_locked(", 1)[0]
    if re.search(r"\b(for|while)\s*\(", unlink) is not None:
        raise InventoryError("timeout cancel helper has a variable-length walk")
    return {
        "status": STATUS,
        "entry_sites": sum(len(sites) for sites in inventory.values()),
        "files": inventory,
        "notes": (
            "Only explicit outer enter callsites are counted. The nested helper "
            "call graph, PendSV assembly masking and direct SysTick ISR "
            "processing must also be assessed; this is not static WCET proof."
        ),
    }


def model(n: int, m: int, queue_bytes: int | None,
          expiries: int) -> dict[str, object]:
    if not 1 <= n <= 254:
        raise InventoryError("task capacity N must be in [1,254]")
    if not 1 <= m <= 32:
        raise InventoryError("owned mutex cap M must be in [1,32]")
    if not 0 <= expiries <= n:
        raise InventoryError("same-tick expiries K must be in [0,N]")
    if queue_bytes is not None and not 1 <= queue_bytes <= sys.maxsize:
        raise InventoryError("queue item bytes Q must be a positive size_t")
    # These are intentionally loose upper envelopes for structural walks:
    # e.g. each owner-chain node may examine M waiter rings of length <=N;
    # ready removal may scan <=N, across <=N owners.
    pi_scans = (m + 1) * n * n
    return {
        "status": STATUS,
        "inputs": {
            "application_task_capacity_N": n,
            "max_mutexes_held_M": m,
            "simultaneous_expiries_K": expiries,
            "queue_item_bytes_Q": queue_bytes,
        },
        "work_envelopes_not_cycles": {
            "ready_fifo_scan_for_removal_at_most_N": n,
            "delta_timeout_insert_scan_at_most_N": n,
            "delta_timeout_cancel_neighbor_updates_O1": 1,
            "event_waiters_examined_at_most_N": n,
            "event_set_total_timeout_unlink_neighbor_updates_at_most_N": n,
            "pi_owner_chain_nodes_at_most_N": n,
            "pi_waiter_and_ready_removal_walks_conservative": pi_scans,
            "mutex_unlock_two_propagations_conservative": 2 * pi_scans,
            "tick_expiry_callback_walks_conservative": expiries * (
                pi_scans + 2 * n + 1),
            "queue_copy_bytes_on_successful_send_or_recv": queue_bytes,
        },
        "unproven_requirements": [
            "Compiled instruction/cycle cost per step, including memcpy(Q)",
            "Longest actual BASEPRI-masked window incl. enter/exit edges",
            "Complete ISR arrival/service, FPU/cache/memory/clock interference",
            "Application-specific mutex tenure H and dispatch upper bound D",
            "Fault/stall behavior excluded from successful-operation bounds",
        ],
    }


def self_test() -> None:
    synthetic = (
        "int first(void) {\n  hrt_port_crit_enter();\n}\n"
        "void second(void) {\n  hrt_port_crit_enter();\n}\n"
    )
    assert [name for name, _ in source_sites(synthetic)] == ["first", "second"]
    sample = model(8, 8, 1024, 8)
    work = sample["work_envelopes_not_cycles"]
    assert work["event_set_total_timeout_unlink_neighbor_updates_at_most_N"] == 8
    assert work["delta_timeout_cancel_neighbor_updates_O1"] == 1
    assert work["pi_waiter_and_ready_removal_walks_conservative"] == 576
    assert work["queue_copy_bytes_on_successful_send_or_recv"] == 1024
    for args in ((0, 8, 4, 0), (8, 0, 4, 0), (8, 8, 0, 9), (8, 8, -1, 0)):
        try:
            model(*args)
        except InventoryError:
            pass
        else:
            raise AssertionError(f"invalid model accepted: {args}")
    output = audit()
    assert output["entry_sites"] == sum(
        sum(functions.values()) for functions in EXPECTED_SITES.values())
    print("Cortex-M critical-section audit self-test: PASS")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--task-capacity", type=int, default=8)
    parser.add_argument("--max-mutexes-held", type=int, default=8)
    parser.add_argument("--queue-item-bytes", type=int)
    parser.add_argument("--expiries", type=int)
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test()
            return 0
        record = audit()
        record["structural_model"] = model(
            args.task_capacity, args.max_mutexes_held,
            args.queue_item_bytes,
            args.expiries if args.expiries is not None else args.task_capacity)
        if args.json:
            print(json.dumps(record, indent=2, sort_keys=True))
        else:
            print(f"Cortex-M audit: {record['entry_sites']} explicit enter() "
                  f"callsites in {len(EXPECTED_SITES)} source files")
            for rel, sites in record["files"].items():
                groups = Counter(site["function"] for site in sites)
                print(f"  {rel}: " + ", ".join(
                    f"{name} x{count}" for name, count in sorted(groups.items())))
            print("Status:", STATUS)
            print("No numerical WCET or interrupt-blocking limit inferred.")
        return 0
    except (InventoryError, OSError) as exc:
        print(f"Cortex-M critical-section audit FAILED: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
