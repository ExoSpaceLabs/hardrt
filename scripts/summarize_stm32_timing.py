#!/usr/bin/env python3
"""Regenerate STM32H755 timing CSV from a single HardRT qualification run.

Observed DWT cycle counts are configuration-specific diagnostics, not WCET.
The source inputs live in the untracked run's raw/ folder; no historical
logs need to be committed or maintained. Fail closed on malformed PASS data.
"""
from __future__ import annotations

import argparse
import csv
import re
import subprocess
import sys
import tempfile
from pathlib import Path

COLUMNS = [
    "case", "metric", "profile", "source_sha", "core_hz", "samples",
    "min_cycles", "avg_cycles", "max_cycles", "source_file",
]
SYNC_METRICS = [
    "sem_take_available", "sem_give_uncontended",
    "mutex_lock_uncontended", "mutex_unlock_uncontended",
    "queue_send_4", "queue_recv_4", "queue_send_16", "queue_recv_16",
    "queue_send_64", "queue_recv_64", "queue_send_256", "queue_recv_256",
    "queue_send_1024", "queue_recv_1024",
]
TRIPLE = re.compile(r"^([a-z_]+)=(\d+) / (\d+) / (\d+) cycles", re.M)
SAMPLE = re.compile(
    r"^min=(\d+) cycles, avg=(\d+) cycles \(sum/count=\d+\), max=(\d+) cycles$",
    re.M,
)


def field(content: str, pattern: str, label: str) -> str:
    match = re.search(pattern, content, re.M)
    if match is None:
        raise ValueError(f"missing {label}")
    return match.group(1)


def row(case: str, metric: str, profile: str, source_sha: str,
        core_hz: int, samples: int, lo: int, avg: int, hi: int,
        source_file: str) -> dict[str, str | int]:
    if core_hz <= 0 or samples <= 0 or not (0 <= lo <= avg <= hi):
        raise ValueError(f"invalid DWT range for {case}/{metric}")
    return dict(zip(COLUMNS, (case, metric, profile, source_sha, core_hz,
                               samples, lo, avg, hi, source_file)))


def parse_timing(path: Path, run: Path, source_sha: str,
                 target_samples: int) -> list[dict[str, str | int]]:
    data = path.read_text(encoding="utf-8", errors="replace")
    if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
        raise ValueError(f"{path.name}: missing unique PASS")
    case = field(data, r"^case=([a-z_]+)$", "case")
    core_hz = int(field(data, r"^SystemCoreClock=(\d+) Hz$", "clock"))
    samples = int(field(data, r"^count=(\d+)$", "sample count"))
    if samples != target_samples:
        raise ValueError(f"{path.name}: {samples} != {target_samples} samples")
    hit = SAMPLE.search(data)
    if hit is None:
        raise ValueError(f"{path.name}: missing primary DWT range")
    profile = field(data, r"^HardRT timing profile=([a-z]+)", "timing profile")
    origin = str(path.relative_to(run))
    rows = [row(case, case, profile, source_sha, core_hz, samples,
                *(int(x) for x in hit.groups()), origin)]
    if case == "scheduler_decision":
        metrics = ("pendsv_save", "pendsv_restore", "pendsv_software",
                   "pendsv_to_task", "irq_tail_to_pendsv")
        triples = {name: (int(lo), int(avg), int(hi))
                   for name, lo, avg, hi in TRIPLE.findall(data)}
        for name in metrics:
            if name not in triples:
                raise ValueError(f"{path.name}: missing {name}")
            rows.append(row(case, name, profile, source_sha, core_hz,
                            samples, *triples[name], origin))
    if case in ("irq_baseline", "irq_hp_nested"):
        count = int(field(data, r"^irq_hp_count=(\d+) hp_work_iterations=\d+$",
                          "nested IRQ count"))
        work = int(field(data, r"^irq_hp_count=\d+ hp_work_iterations=(\d+)$",
                         "nested IRQ workload"))
        triples = {name: (int(lo), int(avg), int(hi))
                   for name, lo, avg, hi in TRIPLE.findall(data)}
        if "irq_hp_handler" not in triples:
            raise ValueError(f"{path.name}: missing nested IRQ payload range")
        lo, avg, hi = triples["irq_hp_handler"]
        if case == "irq_baseline":
            if count != 0 or work != 0 or (lo, avg, hi) != (0, 0, 0):
                raise ValueError("IRQ baseline unexpectedly executed a nested IRQ")
        else:
            if count != samples or work != 128 or lo <= 0:
                raise ValueError("nested IRQ count or payload work mismatch")
            rows.append(row(case, "irq_hp_handler_payload", profile,
                            source_sha, core_hz, count, lo, avg, hi, origin))
    return rows


def parse_sync(run: Path, source_sha: str, target_samples: int
               ) -> list[dict[str, str | int]]:
    source = run / "raw" / "sync_benchmark_metrics.csv"
    if not source.exists():
        return []
    gdb = (run / "raw" / "sync_benchmark_gdb.log").read_text(
        encoding="utf-8", errors="replace")
    if len(re.findall(r"^RESULT: PASS$", gdb, re.M)) != 1:
        raise ValueError("sync benchmark missing unique PASS")
    core_hz = int(field(gdb, r"^core_hz=(\d+)", "sync clock"))
    with source.open(newline="", encoding="utf-8") as stream:
        reader = list(csv.DictReader(stream))
    if len(reader) != 14:
        raise ValueError(f"sync benchmark expected 14 rows; got {len(reader)}")
    rows = []
    for number, item in enumerate(reader):
        if int(item["id"]) != number or int(item["count"]) != target_samples:
            raise ValueError("sync benchmark row index/sample count mismatch")
        for metric, prefix in (("api", "api"), ("masked", "masked")):
            rows.append(row("sync_" + SYNC_METRICS[number], metric, "diagnostic",
                            source_sha, core_hz, target_samples,
                            *(int(item[prefix + "_" + part])
                              for part in ("min", "avg", "max")),
                            str(source.relative_to(run))))
    return rows


def parse_periodic(run: Path, source_sha: str
                   ) -> list[dict[str, str | int]]:
    path = run / "raw" / "periodic_delay_gdb.log"
    if not path.exists():
        return []
    data = path.read_text(encoding="utf-8", errors="replace")
    if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
        raise ValueError("periodic validation missing unique PASS")
    hit = re.search(
        r"^periodic_tick_to_task=(\d+) / (\d+) / (\d+) cycles "
        r"\(min/avg/max\); samples=(\d+)$", data, re.M)
    if hit is None:
        raise ValueError("periodic validation missing DWT data")
    lo, avg, hi, samples = (int(x) for x in hit.groups())
    # Periodic validator runs at a fixed 16-release workload.
    if samples != 16:
        raise ValueError("periodic release count must be 16")
    # The validation GDB record now includes the actual hardware clock.
    core_hz = int(field(data, r"^periodic_core_hz=(\d+)$", "periodic clock"))
    return [row("periodic_delay", "periodic_tick_to_task", "none",
                source_sha, core_hz, samples, lo, avg, hi,
                str(path.relative_to(run)))]


MASKING_NAMES = ("low_unmasked", "low_masked", "high_masked")
MASKING_RESULT = re.compile(
    r"^masking_result=([a-z_]+) count=(\d+) irq_count=(\d+) "
    r"handler_basepri=(\d+) min=(\d+) avg=(\d+) max=(\d+)$", re.M,
)


def parse_masking(run: Path, source_sha: str, target_samples: int
                  ) -> list[dict[str, str | int]]:
    """Fail closed on incomplete or mislabeled masked/unmasked IRQ evidence."""
    path = run / "raw" / "basepri_masking_gdb.log"
    if not path.is_file():
        raise ValueError(f"missing BASEPRI masking GDB evidence: {path}")
    data = path.read_text(encoding="utf-8", errors="replace")
    if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
        raise ValueError("BASEPRI masking image missing unique PASS")
    if int(field(data, r"^masking_samples=(\d+) error=\d+$",
                 "masking samples")) != target_samples:
        raise ValueError("BASEPRI masking image sample count mismatch")
    if int(field(data, r"^masking_samples=\d+ error=(\d+)$",
                 "masking firmware error")) != 0:
        raise ValueError("BASEPRI masking firmware error is nonzero")
    hz = int(field(data, r"^SystemCoreClock=(\d+) Hz$", "masking clock"))
    config = re.search(
        r"^masking_config=ceiling_basepri=(\d+) low_priority=(\d+) "
        r"high_priority=(\d+) work_iterations=(\d+) final_basepri=(\d+)$",
        data, re.M,
    )
    if config is None:
        raise ValueError("missing BASEPRI masking NVIC/critical-section setup")
    ceiling, low_prio, high_prio, work_count, final_mask = (
        int(value) for value in config.groups())
    if (ceiling <= 0 or low_prio != high_prio + 2 or
            work_count != 128 or final_mask != 0):
        raise ValueError("invalid BASEPRI IRQ priorities, work or final mask")
    records = MASKING_RESULT.findall(data)
    if len(records) != len(MASKING_NAMES):
        raise ValueError("BASEPRI masking result matrix incomplete or duplicated")
    origin = str(path.relative_to(run))
    rows = []
    for expected_name, record in zip(MASKING_NAMES, records):
        name, count, irq_count, observed_mask, lo, avg, hi = record
        count, irq_count, observed_mask, lo, avg, hi = map(
            int, (count, irq_count, observed_mask, lo, avg, hi))
        expected_mask = ceiling if expected_name == "high_masked" else 0
        if (name != expected_name or count != target_samples or
                irq_count != target_samples or
                observed_mask != expected_mask or lo == 0):
            raise ValueError(f"invalid BASEPRI masking count/IRQ state: {name}")
        rows.append(row("basepri_" + name, "nvic_pend_to_irq_c_entry",
                        "none", source_sha, hz, count, lo, avg, hi, origin))
    work = re.search(
        r"^masking_work=min=(\d+) avg=(\d+) max=(\d+)$", data, re.M)
    if work is None:
        raise ValueError("missing BASEPRI synthetic masked-work duration")
    lo, avg, hi = (int(value) for value in work.groups())
    if lo == 0:
        raise ValueError("BASEPRI masked-work duration must be positive")
    rows.append(row("basepri_low_masked", "synthetic_masked_work",
                    "none", source_sha, hz, target_samples,
                    lo, avg, hi, origin))
    return rows



EVENT_TIMED_WAITERS = (1, 8, 16, 32)


def parse_event_timed(run: Path, source_sha: str,
                      target_samples: int, adverse: bool = False
                      ) -> list[dict[str, str | int]]:
    """One GDB PASS and internally consistent timed waiters per image."""
    rows: list[dict[str, str | int]] = []
    prefix = "event_timed_deep" if adverse else "event_timed"
    for expected in EVENT_TIMED_WAITERS:
        path = run / "raw" / f"{prefix}_{expected}_gdb.log"
        if not path.is_file():
            raise ValueError(f"missing timed-event masking evidence: {path.name}")
        data = path.read_text(encoding="utf-8", errors="replace")
        if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
            raise ValueError(f"{path.name}: missing unique PASS")
        hz = int(field(data, r"^SystemCoreClock=(\d+) Hz$", "clock"))
        meta = re.search(
            r"^event_timed_waiters=(\d+) samples=(\d+) error=(\d+)$",
            data, re.M)
        counts = re.search(
            r"^event_timed_irqs=(\d+) wakes=(\d+) rearmed_waiters=(\d+) "
            r"event_bits=(\d+) profiled=(\d+)$", data, re.M)
        triple = re.search(
            r"^event_timed_masked=min=(\d+) avg=(\d+) max=(\d+) cycles$",
            data, re.M)
        bracket = re.search(
            r"^event_timed_bracket=min=(\d+) avg=(\d+) max=(\d+) "
            r"cycles profiled=(\d+)$", data, re.M)
        masks = re.search(
            r"^event_timed_basepri_pre=(\d+) restored=(\d+)$", data, re.M)
        if (meta is None or counts is None or triple is None or
                bracket is None or masks is None):
            raise ValueError(f"{path.name}: invalid timed-event mask/bracket schema")
        waiters, samples, error = (int(x) for x in meta.groups())
        irqs, wakes, rearmed, bits, profiled = (
            int(x) for x in counts.groups())
        lo, avg, hi = (int(x) for x in triple.groups())
        blo, bavg, bhi, bcount = (int(x) for x in bracket.groups())
        pre_mask, restored_mask = (int(x) for x in masks.groups())
        order = re.search(r"^event_timed_adverse_order=(\d+)$", data, re.M)
        if ((adverse and (order is None or order.group(1) != "1")) or
                (not adverse and order is not None and order.group(1) != "0")):
            raise ValueError(f"{path.name}: invalid deadline-order provenance")
        if (waiters != expected or samples != target_samples or error != 0 or
                irqs != samples or wakes != waiters * samples or
                rearmed != waiters or bits != 0 or profiled != samples or
                bcount != samples or pre_mask != 0 or restored_mask != 0 or
                lo == 0 or blo < lo or bavg < avg or bhi < hi or
                blo > bavg or bavg > bhi):
            raise ValueError(f"{path.name}: timed-waiter or paired DWT bracket count mismatch")
        source = str(path.relative_to(run))
        rows.append(row(f"{prefix}_{expected}",
                        "event_set_isr_critical_interior",
                        "crit", source_sha, hz, samples, lo, avg, hi, source))
        rows.append(row(f"{prefix}_{expected}",
                        "event_set_isr_basepri_raise_restore_bracket",
                        "crit", source_sha, hz, samples, blo, bavg, bhi, source))
    return rows



def parse_timeout_batch(run: Path, source_sha: str,
                        target_samples: int,
                        mutex: bool) -> list[dict[str, str | int]]:
    """One exact 1/8/16/32 software-tick expiry matrix, two DWT windows."""
    rows: list[dict[str, str | int]] = []
    primitive = "mutex" if mutex else "sem"
    for expected in EVENT_TIMED_WAITERS:
        path = run / "raw" / f"timeout_batch_{primitive}_{expected}_gdb.log"
        if not path.is_file():
            raise ValueError(f"{path.name}: missing batch expiry evidence")
        data = path.read_text(encoding="utf-8", errors="replace")
        if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
            raise ValueError(f"{path.name}: missing unique PASS")
        hz = int(field(data, r"^SystemCoreClock=(\d+) Hz$", "batch clock"))
        meta = re.search(
            r"^timeout_batch_mutex=(\d+) waiters=(\d+) "
            r"samples=(\d+) error=(\d+)$", data, re.M)
        counts = re.search(
            r"^timeout_batch_irqs=(\d+) wakes=(\d+) rearmed=(\d+) "
            r"tick=(\d+) owner_id=(\d+)$", data, re.M)
        inside = re.search(
            r"^timeout_batch_masked=min=(\d+) avg=(\d+) max=(\d+) "
            r"cycles profiled=(\d+)$", data, re.M)
        bracket = re.search(
            r"^timeout_batch_bracket=min=(\d+) avg=(\d+) max=(\d+) "
            r"cycles profiled=(\d+)$", data, re.M)
        masks = re.search(
            r"^timeout_batch_basepri_pre=(\d+) restored=(\d+)$",
            data, re.M)
        pi = re.search(
            r"^timeout_batch_owner_prio_pre=(\d+) post=(\d+)$",
            data, re.M)
        donate = re.search(
            r"^timeout_batch_pi_donate=count=(\d+) min=(\d+) "
            r"avg=(\d+) max=(\d+) cycles$", data, re.M)
        withdraw = re.search(
            r"^timeout_batch_pi_withdraw=count=(\d+) min=(\d+) "
            r"avg=(\d+) max=(\d+) cycles$", data, re.M)
        if any(record is None for record in
               (meta, counts, inside, bracket, masks, pi, donate, withdraw)):
            raise ValueError(f"{path.name}: incomplete batch expiry schema")
        mode, waiters, samples, err = (int(x) for x in meta.groups())
        irqs, wakes, rearmed, tick, owner = (
            int(x) for x in counts.groups())
        lo, avg, hi, count = (int(x) for x in inside.groups())
        blo, bavg, bhi, bcount = (int(x) for x in bracket.groups())
        before, restored = (int(x) for x in masks.groups())
        pi_before, pi_after = (int(x) for x in pi.groups())
        dc, dmin, davg, dmax = (int(x) for x in donate.groups())
        wc, wmin, wavg, wmax = (int(x) for x in withdraw.groups())
        if (mode != int(mutex) or waiters != expected or
                samples != target_samples or err != 0 or
                irqs != samples or wakes != waiters * samples or
                rearmed != waiters or tick != samples or
                owner > waiters or count != samples or bcount != samples or
                lo == 0 or lo > avg or avg > hi or
                blo < lo or bavg < avg or bhi < hi or
                blo > bavg or bavg > bhi or
                before != 0 or restored != 0 or
                pi_before != (0 if mutex else 2) or pi_after != 2 or
                (mutex and (
                    dc != waiters * (samples + 1) or
                    wc != waiters * samples or
                    dmin == 0 or dmin > davg or davg > dmax or
                    wmin == 0 or wmin > wavg or wavg > wmax)) or
                (not mutex and (dc != 0 or wc != 0 or
                                any((dmin, davg, dmax,
                                     wmin, wavg, wmax))))):
            raise ValueError(f"{path.name}: count/mask/PI or bracket mismatch")
        case = f"timeout_batch_{primitive}_{expected}"
        source = str(path.relative_to(run))
        rows.append(row(case, "tick_expiry_critical_interior",
                        "crit", source_sha, hz, samples, lo, avg, hi, source))
        rows.append(row(case, "tick_expiry_basepri_raise_restore_bracket",
                        "crit", source_sha, hz, samples, blo, bavg, bhi, source))
        if mutex:
            rows.append(row(case, "mutex_pi_donation_propagation",
                            "crit", source_sha, hz, dc,
                            dmin, davg, dmax, source))
            rows.append(row(case, "mutex_pi_timeout_withdrawal_propagation",
                            "crit", source_sha, hz, wc,
                            wmin, wavg, wmax, source))
    return rows


def parse_standard_timing(run: Path, source_sha: str,
                          target_samples: int) -> list[dict[str, str | int]]:
    raw = run / "raw"
    results: list[dict[str, str | int]] = []
    for pattern in ("timing_*_gdb.log", "tick_*_gdb.log"):
        for path in sorted(raw.glob(pattern)):
            # tick image has no 'case=' line, but shares the DWT range schema.
            if pattern.startswith("tick"):
                data = path.read_text(encoding="utf-8", errors="replace")
                if len(re.findall(r"^RESULT: PASS$", data, re.M)) != 1:
                    raise ValueError(f"{path.name}: missing unique PASS")
                clock = int(field(data, r"^SystemCoreClock=(\d+) Hz$", "tick clock"))
                n = int(field(data, r"^count=(\d+)$", "tick samples"))
                match = SAMPLE.search(data)
                if n != target_samples or match is None:
                    raise ValueError(f"{path.name}: invalid tick samples/range")
                case = path.name.removesuffix("_gdb.log")
                results.append(row(case, "tick_from_isr", "none", source_sha,
                                   clock, n, *(int(v) for v in match.groups()),
                                   str(path.relative_to(run))))
            else:
                results.extend(parse_timing(path, run, source_sha, target_samples))
    results.extend(parse_sync(run, source_sha, target_samples))
    results.extend(parse_periodic(run, source_sha))
    return results


def export(run: Path, output: Path, source_sha: str,
           target_samples: int, mode: str) -> int:
    raw = run / "raw"
    if not raw.is_dir():
        raise ValueError(f"missing raw directory: {raw}")
    results: list[dict[str, str | int]] = []
    if mode == "masking":
        results.extend(parse_masking(run, source_sha, target_samples))
    elif mode == "event-timed":
        results.extend(parse_event_timed(run, source_sha, target_samples))
    elif mode == "event-timed-deep":
        results.extend(parse_event_timed(run, source_sha, target_samples,
                                         adverse=True))
    elif mode == "timeout-batch-sem":
        results.extend(parse_timeout_batch(run, source_sha, target_samples,
                                           mutex=False))
    elif mode == "timeout-batch-mutex":
        results.extend(parse_timeout_batch(run, source_sha, target_samples,
                                           mutex=True))
    elif mode == "rt-gaps":
        results.extend(parse_event_timed(run, source_sha, target_samples))
        results.extend(parse_event_timed(run, source_sha, target_samples,
                                         adverse=True))
        results.extend(parse_timeout_batch(run, source_sha, target_samples,
                                           mutex=False))
        results.extend(parse_timeout_batch(run, source_sha, target_samples,
                                           mutex=True))
    else:
        results.extend(parse_standard_timing(run, source_sha, target_samples))
    if mode != "functional" and not results:
        raise ValueError("no hardware timing records to export")
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=COLUMNS)
        writer.writeheader()
        writer.writerows(results)
    return len(results)


def self_test() -> None:
    with tempfile.TemporaryDirectory() as temp:
        run = Path(temp)
        raw = run / "raw"
        raw.mkdir()
        (raw / "timing_yield_switch_gdb.log").write_text(
            "case=yield_switch\nSystemCoreClock=64000000 Hz\n"
            "HardRT timing profile=none\ncount=8\n"
            "min=100 cycles, avg=120 cycles (sum/count=120), max=130 cycles\n"
            "RESULT: PASS\n", encoding="utf-8")
        output = run / "metrics.csv"
        assert export(run, output, "abc", 8, "benchmark") == 1
        with output.open(newline="", encoding="utf-8") as file:
            assert next(csv.DictReader(file))["metric"] == "yield_switch"
        for case, irq_count, work, triple in (
            ("irq_baseline", 0, 0, "0 / 0 / 0"),
            ("irq_hp_nested", 8, 128, "150 / 170 / 190"),
        ):
            (raw / f"timing_{case}_gdb.log").write_text(
                f"case={case}\nSystemCoreClock=64000000 Hz\n"
                "HardRT timing profile=none\ncount=8\n"
                "min=700 cycles, avg=800 cycles (sum/count=800), max=900 cycles\n"
                f"irq_hp_count={irq_count} hp_work_iterations={work}\n"
                f"irq_hp_handler={triple} cycles (min/avg/max)\n"
                "RESULT: PASS\n", encoding="utf-8")
        assert export(run, output, "abc", 8, "interference") == 4
        # Test the *CLI* contract, not just export(): a previous hardware
        # runner failed because argparse rejected --mode interference even
        # though the underlying export() accepted it.
        cli_output = run / "cli_metrics.csv"
        cli = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()),
             "--run-dir", str(run), "--output", str(cli_output),
             "--source-sha", "abc", "--samples", "8",
             "--mode", "interference"],
            check=False, capture_output=True, text=True,
        )
        assert cli.returncode == 0, cli.stderr
        with cli_output.open(newline="", encoding="utf-8") as file:
            csv_rows = list(csv.DictReader(file))
        assert len(csv_rows) == 4
        assert {item["case"] for item in csv_rows} == {
            "yield_switch", "irq_baseline", "irq_hp_nested"}
        (raw / "timing_irq_hp_nested_gdb.log").write_text(
            (raw / "timing_irq_hp_nested_gdb.log").read_text(
                encoding="utf-8").replace("irq_hp_count=8", "irq_hp_count=7"),
            encoding="utf-8")
        try:
            export(run, output, "abc", 8, "interference")
        except ValueError:
            pass
        else:
            raise AssertionError("incorrect IRQ sample count accepted")
        (raw / "timing_irq_baseline_gdb.log").unlink()
        (raw / "timing_irq_hp_nested_gdb.log").unlink()
        # Production CLI roundtrip: --mode masking must be accepted by
        # argparse, not merely by the private export() helper.
        (raw / "timing_yield_switch_gdb.log").unlink()
        (raw / "basepri_masking_gdb.log").write_text(
            "SystemCoreClock=64000000 Hz\n"
            "masking_samples=8 error=0\n"
            "masking_config=ceiling_basepri=80 low_priority=6 "
            "high_priority=4 work_iterations=128 final_basepri=0\n"
            "masking_result=low_unmasked count=8 irq_count=8 "
            "handler_basepri=0 min=100 avg=120 max=130\n"
            "masking_result=low_masked count=8 irq_count=8 "
            "handler_basepri=0 min=400 avg=420 max=430\n"
            "masking_result=high_masked count=8 irq_count=8 "
            "handler_basepri=80 min=100 avg=120 max=130\n"
            "masking_work=min=300 avg=320 max=330\n"
            "RESULT: PASS\n", encoding="utf-8")
        cli_output = run / "basepri_cli.csv"
        cli = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()),
             "--run-dir", str(run), "--output", str(cli_output),
             "--source-sha", "abc", "--samples", "8",
             "--mode", "masking"],
            check=False, capture_output=True, text=True,
        )
        assert cli.returncode == 0, cli.stderr
        with cli_output.open(newline="", encoding="utf-8") as file:
            csv_rows = list(csv.DictReader(file))
        assert len(csv_rows) == 4
        assert {item["case"] for item in csv_rows} == {
            "basepri_low_unmasked", "basepri_low_masked",
            "basepri_high_masked"}
        (raw / "basepri_masking_gdb.log").write_text(
            (raw / "basepri_masking_gdb.log").read_text(
                encoding="utf-8").replace(
                    "masking_result=high_masked count=8",
                    "masking_result=high_masked count=7"),
            encoding="utf-8")
        try:
            export(run, cli_output, "abc", 8, "masking")
        except ValueError:
            pass
        else:
            raise AssertionError("incorrect BASEPRI IRQ sample count accepted")
        (raw / "basepri_masking_gdb.log").unlink()
        combined_fixtures: dict[str, str] = {}
        # Timed mass-wake export is a strict, complete 1/8/16/32 matrix.
        for w in EVENT_TIMED_WAITERS:
            (raw / f"event_timed_{w}_gdb.log").write_text(
                f"SystemCoreClock=64000000 Hz\n"
                f"event_timed_waiters={w} samples=8 error=0\n"
                f"event_timed_irqs=8 wakes={w * 8} rearmed_waiters={w} "
                "event_bits=0 profiled=8\n"
                f"event_timed_masked=min=100 avg=120 max=140 cycles\n"
                f"event_timed_bracket=min=108 avg=128 max=148 cycles profiled=8\n"
                f"event_timed_basepri_pre=0 restored=0\n"
                "RESULT: PASS\n", encoding="utf-8")
        cli_output = run / "event_timed_cli.csv"
        cli = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()),
             "--run-dir", str(run), "--output", str(cli_output),
             "--source-sha", "abc", "--samples", "8",
             "--mode", "event-timed"],
            check=False, capture_output=True, text=True,
        )
        assert cli.returncode == 0, cli.stderr
        with cli_output.open(newline="", encoding="utf-8") as file:
            csv_rows = list(csv.DictReader(file))
        assert len(csv_rows) == 8
        assert {item["case"] for item in csv_rows} == {
            "event_timed_1", "event_timed_8", "event_timed_16",
            "event_timed_32"}
        assert {item["metric"] for item in csv_rows} == {
            "event_set_isr_critical_interior",
            "event_set_isr_basepri_raise_restore_bracket"}
        for w in EVENT_TIMED_WAITERS:
            path = raw / f"event_timed_{w}_gdb.log"
            combined_fixtures[path.name] = path.read_text(encoding="utf-8")
        (raw / "event_timed_32_gdb.log").write_text(
            (raw / "event_timed_32_gdb.log").read_text(
                encoding="utf-8").replace("wakes=256", "wakes=255"),
            encoding="utf-8")
        try:
            export(run, cli_output, "abc", 8, "event-timed")
        except ValueError:
            pass
        else:
            raise AssertionError("event mass-wake count corruption accepted")
        for w in EVENT_TIMED_WAITERS:
            (raw / f"event_timed_{w}_gdb.log").unlink()
        # Reversed deadlines must have independent result files and a
        # required order marker, not merely the correct W/wake counts.
        for w in EVENT_TIMED_WAITERS:
            (raw / f"event_timed_deep_{w}_gdb.log").write_text(
                f"SystemCoreClock=64000000 Hz\n"
                f"event_timed_waiters={w} samples=8 error=0\n"
                f"event_timed_irqs=8 wakes={w * 8} rearmed_waiters={w} "
                "event_bits=0 profiled=8\n"
                f"event_timed_masked=min=100 avg=120 max=140 cycles\n"
                f"event_timed_bracket=min=108 avg=128 max=148 cycles profiled=8\n"
                f"event_timed_basepri_pre=0 restored=0\n"
                "event_timed_adverse_order=1\n"
                "RESULT: PASS\n", encoding="utf-8")
        cli_output = run / "event_timed_deep_cli.csv"
        cli = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()),
             "--run-dir", str(run), "--output", str(cli_output),
             "--source-sha", "abc", "--samples", "8",
             "--mode", "event-timed-deep"],
            check=False, capture_output=True, text=True,
        )
        assert cli.returncode == 0, cli.stderr
        with cli_output.open(newline="", encoding="utf-8") as file:
            csv_rows = list(csv.DictReader(file))
        assert len(csv_rows) == 8
        assert {item["case"] for item in csv_rows} == {
            "event_timed_deep_1", "event_timed_deep_8",
            "event_timed_deep_16", "event_timed_deep_32"}
        assert {item["metric"] for item in csv_rows} == {
            "event_set_isr_critical_interior",
            "event_set_isr_basepri_raise_restore_bracket"}
        for w in EVENT_TIMED_WAITERS:
            path = raw / f"event_timed_deep_{w}_gdb.log"
            combined_fixtures[path.name] = path.read_text(encoding="utf-8")
        (raw / "event_timed_deep_32_gdb.log").write_text(
            (raw / "event_timed_deep_32_gdb.log").read_text(
                encoding="utf-8").replace("event_timed_adverse_order=1",
                                           "event_timed_adverse_order=0"),
            encoding="utf-8")
        try:
            export(run, cli_output, "abc", 8, "event-timed-deep")
        except ValueError:
            pass
        else:
            raise AssertionError("incorrect deep-unlink ordering accepted")
        # A PASS marker is insufficient: an impossible bracket must fail.
        corrected = (raw / "event_timed_deep_32_gdb.log").read_text(
            encoding="utf-8").replace("event_timed_adverse_order=0",
                                       "event_timed_adverse_order=1")
        (raw / "event_timed_deep_32_gdb.log").write_text(
            corrected.replace("min=108 avg=128 max=148 cycles",
                              "min=108 avg=110 max=148 cycles"),
            encoding="utf-8")
        try:
            export(run, cli_output, "abc", 8, "event-timed-deep")
        except ValueError:
            pass
        else:
            raise AssertionError("bracket shorter than interior accepted")
        for w in EVENT_TIMED_WAITERS:
            (raw / f"event_timed_deep_{w}_gdb.log").unlink()
        # Genuine K timeout expiries, unlike event satisfaction. PI mode
        # records owner priority donation=0 and withdrawal=2 per tick.
        for primitive, pi_before in (("sem", 2), ("mutex", 0)):
            mode_value = int(primitive == "mutex")
            for w in EVENT_TIMED_WAITERS:
                (raw / f"timeout_batch_{primitive}_{w}_gdb.log").write_text(
                    "SystemCoreClock=64000000 Hz\n"
                    f"timeout_batch_mutex={mode_value} waiters={w} samples=8 error=0\n"
                    f"timeout_batch_irqs=8 wakes={w * 8} rearmed={w} "
                    "tick=8 owner_id=0\n"
                    "timeout_batch_masked=min=100 avg=120 max=140 cycles profiled=8\n"
                    "timeout_batch_bracket=min=108 avg=128 max=148 cycles profiled=8\n"
                    "timeout_batch_basepri_pre=0 restored=0\n"
                    f"timeout_batch_owner_prio_pre={pi_before} post=2\n"
                    f"timeout_batch_pi_donate=count={w * 9 if mode_value else 0} "
                    f"min={100 if mode_value else 0} avg={120 if mode_value else 0} "
                    f"max={140 if mode_value else 0} cycles\n"
                    f"timeout_batch_pi_withdraw=count={w * 8 if mode_value else 0} "
                    f"min={100 if mode_value else 0} avg={120 if mode_value else 0} "
                    f"max={140 if mode_value else 0} cycles\n"
                    "RESULT: PASS\n", encoding="utf-8")
            output = run / f"timeout_batch_{primitive}_cli.csv"
            cli = subprocess.run(
                [sys.executable, str(Path(__file__).resolve()),
                 "--run-dir", str(run), "--output", str(output),
                 "--source-sha", "abc", "--samples", "8",
                 "--mode", f"timeout-batch-{primitive}"],
                check=False, capture_output=True, text=True,
            )
            assert cli.returncode == 0, cli.stderr
            with output.open(newline="", encoding="utf-8") as file:
                rows = list(csv.DictReader(file))
            assert len(rows) == (16 if mode_value else 8)
            assert {x["case"] for x in rows} == {
                f"timeout_batch_{primitive}_{w}" for w in EVENT_TIMED_WAITERS}
            assert {x["metric"] for x in rows} == ({
                "tick_expiry_critical_interior",
                "tick_expiry_basepri_raise_restore_bracket",
                "mutex_pi_donation_propagation",
                "mutex_pi_timeout_withdrawal_propagation"
            } if mode_value else {
                "tick_expiry_critical_interior",
                "tick_expiry_basepri_raise_restore_bracket"
            })
            for w in EVENT_TIMED_WAITERS:
                path = raw / f"timeout_batch_{primitive}_{w}_gdb.log"
                combined_fixtures[path.name] = path.read_text(encoding="utf-8")
            target = raw / f"timeout_batch_{primitive}_32_gdb.log"
            good = target.read_text(encoding="utf-8")
            target.write_text(
                good.replace(f"wakes={32 * 8}", "wakes=255"),
                encoding="utf-8")
            try:
                export(run, output, "abc", 8,
                       f"timeout-batch-{primitive}")
            except ValueError:
                pass
            else:
                raise AssertionError("incorrect timeout batch wake count accepted")
            for w in EVENT_TIMED_WAITERS:
                (raw / f"timeout_batch_{primitive}_{w}_gdb.log").unlink()
        # The grouped mode must require all four complete matrices at once.
        assert len(combined_fixtures) == 16
        for name, content in combined_fixtures.items():
            (raw / name).write_text(content, encoding="utf-8")
        group_csv = run / "rt_gaps_cli.csv"
        cli = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()),
             "--run-dir", str(run), "--output", str(group_csv),
             "--source-sha", "abc", "--samples", "8",
             "--mode", "rt-gaps"],
            check=False, capture_output=True, text=True,
        )
        assert cli.returncode == 0, cli.stderr
        with group_csv.open(newline="", encoding="utf-8") as file:
            group_rows = list(csv.DictReader(file))
        assert len(group_rows) == 40
        assert {item["case"] for item in group_rows} == {
            stem.removesuffix("_gdb.log") for stem in combined_fixtures}
        (raw / "timeout_batch_mutex_32_gdb.log").unlink()
        try:
            export(run, group_csv, "abc", 8, "rt-gaps")
        except ValueError:
            pass
        else:
            raise AssertionError("incomplete grouped RT qualification accepted")
        for name in combined_fixtures:
            (raw / name).unlink(missing_ok=True)
        (raw / "timing_yield_switch_gdb.log").write_text("RESULT: FAIL\n")
        try:
            export(run, output, "abc", 8, "benchmark")
        except ValueError:
            pass
        else:
            raise AssertionError("malformed fixture accepted")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-dir", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--source-sha")
    parser.add_argument("--samples", type=int)
    parser.add_argument("--mode", choices=("all", "functional", "benchmark", "interference", "masking", "event-timed", "event-timed-deep", "timeout-batch-sem", "timeout-batch-mutex", "rt-gaps"),
                        default="all")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test()
            print("STM32 timing export self-test: PASS")
            return 0
        if (args.run_dir is None or args.output is None or
                not args.source_sha or not args.samples or args.samples < 1):
            parser.error("run-dir, output, source-sha, and positive samples required")
        count = export(args.run_dir, args.output, args.source_sha,
                       args.samples, args.mode)
        print(f"exported {count} DWT metric rows to {args.output}")
        return 0
    except (ValueError, OSError, KeyError) as exc:
        print(f"STM32 timing export rejected: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
