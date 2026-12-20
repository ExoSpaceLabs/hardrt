#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -Eeuo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/stm32_qualification_results.sh
source "$ROOT_DIR/scripts/stm32_qualification_results.sh"

reset_cases() {
  KINDS=(); NAMES=(); STATUSES=(); CRITERIA=(); EVIDENCE=(); NOTES=()
}
die() { echo "FAIL: $*" >&2; exit 1; }

# Exact failing physical test matrix: names without ' timing' ARE benchmarks.
reset_cases
hrt_qual_record probe "Board probe" PASS "probe" "" ""
for ((i=0; i<16; i++)); do
  hrt_qual_record functional "Functional $i" PASS "functional" "" ""
done
for ((i=0; i<52; i++)); do
  hrt_qual_record benchmark "DWT legacy_$i timing" PASS "benchmark" "" ""
done
for name in "DWT same-priority yield-to-peer latency" \
            "DWT isolated READY-selection latency" \
            "DWT semaphore task-to-task handoff" \
            "DWT contended mutex PI handoff"; do
  hrt_qual_record benchmark "$name" PASS "benchmark" "" ""
done
hrt_qual_count
(( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "probe count"
(( FUNCTIONAL_PASS == 16 && FUNCTIONAL_FAIL == 0 )) || die "functional count"
(( BENCHMARK_PASS == 56 && BENCHMARK_FAIL == 0 )) || die "benchmark count"

# FAIL cannot be swallowed into another category.
reset_cases
hrt_qual_record probe "Board probe" PASS "" "" ""
hrt_qual_record benchmark "A renamed benchmark" FAIL "" "" ""
hrt_qual_count
(( PROBE_PASS == 1 && BENCHMARK_FAIL == 1 && FUNCTIONAL_PASS == 0 )) ||
  die "failure classification"

# Invalid metadata is rejected before recording.
if hrt_qual_record "not-a-category" "wrong" PASS "" "" "" 2>/dev/null; then
  die "unrecognized category accepted"
fi
if hrt_qual_record benchmark "wrong" UNKNOWN "" "" "" 2>/dev/null; then
  die "unrecognized status accepted"
fi
(( ${#KINDS[@]} == 2 )) || die "invalid record leaked into results"

# Optional masked-IRQ pilot must account for exactly three benchmark cases,
# without changing the mandatory unfiltered 16/56 acceptance matrix.
reset_cases
hrt_qual_record probe "Board probe" PASS "" "" ""
for name in low_unmasked low_masked high_masked; do
  hrt_qual_record benchmark "DWT BASEPRI $name IRQ response" PASS "" "" ""
done
hrt_qual_count
(( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "BASEPRI pilot board probe"
(( BENCHMARK_PASS == 3 && BENCHMARK_FAIL == 0 )) || die "BASEPRI pilot benchmark count"
(( FUNCTIONAL_PASS == 0 && FUNCTIONAL_FAIL == 0 )) || die "BASEPRI pilot functional isolation"

# Optional timed event mass-wake pilot has four independent W populations;
# it must never inflate the mandatory unfiltered 16/56 release matrix.
reset_cases
hrt_qual_record probe "Board probe" PASS "" "" ""
for w in 1 8 16 32; do
  hrt_qual_record benchmark "DWT timed event mass-wake, $w waiters" PASS "" "" ""
done
hrt_qual_count
(( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "timed event pilot board probe"
(( BENCHMARK_PASS == 4 && BENCHMARK_FAIL == 0 )) || die "timed event pilot benchmark count"
(( FUNCTIONAL_PASS == 0 && FUNCTIONAL_FAIL == 0 )) || die "timed event pilot functional isolation"

# The adverse deadline timed event pilot remains a separate four-case
# development-only matrix. Nothing is added to the 16/56 release suite.
reset_cases
hrt_qual_record probe "Board probe" PASS "" "" ""
for w in 1 8 16 32; do
  hrt_qual_record benchmark "DWT adverse deadline timed event mass-wake, $w waiters" PASS "" "" ""
done
hrt_qual_count
(( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "adverse timed event probe"
(( BENCHMARK_PASS == 4 && BENCHMARK_FAIL == 0 )) || die "adverse timed event benchmark count"
(( FUNCTIONAL_PASS == 0 && FUNCTIONAL_FAIL == 0 )) || die "adverse timed event isolation"

# Both new same-tick timeout campaigns are development-only, 4 images each.
# Never count these 8 diagnostics toward the canonical 16/56 matrix.
for primitive in sem mutex; do
  reset_cases
  hrt_qual_record probe "Board probe" PASS "" "" ""
  for w in 1 8 16 32; do
    hrt_qual_record benchmark "DWT $primitive timed expiry batch, $w waiters" PASS "" "" ""
  done
  hrt_qual_count
  (( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "timeout $primitive board probe"
  (( BENCHMARK_PASS == 4 && BENCHMARK_FAIL == 0 )) || die "timeout $primitive case count"
  (( FUNCTIONAL_PASS == 0 && FUNCTIONAL_FAIL == 0 )) || die "timeout $primitive functional isolation"
done

# One combined 16-case RT timing-gap diagnostic is still NOT the mandatory
# release 16-functional/56-benchmark matrix. Validate distinct accounting.
reset_cases
hrt_qual_record probe "Board probe" PASS "" "" ""
for family in event_timed event_timed_deep timeout_batch_sem timeout_batch_mutex; do
  for w in 1 8 16 32; do
    hrt_qual_record benchmark "DWT $family $w" PASS "" "" ""
  done
done
hrt_qual_count
(( PROBE_PASS == 1 && PROBE_FAIL == 0 )) || die "grouped RT board probe"
(( BENCHMARK_PASS == 16 && BENCHMARK_FAIL == 0 )) || die "grouped RT benchmark count"
(( FUNCTIONAL_PASS == 0 && FUNCTIONAL_FAIL == 0 )) || die "grouped RT functional isolation"

echo "STM32 qualification result accounting: PASS"
