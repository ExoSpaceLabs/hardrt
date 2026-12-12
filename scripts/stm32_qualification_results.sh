#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Host-only qualification accounting: classification is explicit metadata.
# A human-readable title is never a reliable test type.

hrt_qual_record() {
  local kind="$1" name="$2" status="$3" criterion="$4" evidence="$5" notes="$6"
  case "$kind" in
    probe|functional|benchmark) ;;
    *) echo "Invalid qualification case type: $kind" >&2; return 2 ;;
  esac
  case "$status" in
    PASS|FAIL) ;;
    *) echo "Invalid qualification case status: $status" >&2; return 2 ;;
  esac
  KINDS+=("$kind")
  NAMES+=("$name")
  STATUSES+=("$status")
  CRITERIA+=("$criterion")
  EVIDENCE+=("$evidence")
  NOTES+=("$notes")
}

hrt_qual_count() {
  PROBE_PASS=0
  PROBE_FAIL=0
  FUNCTIONAL_PASS=0
  FUNCTIONAL_FAIL=0
  BENCHMARK_PASS=0
  BENCHMARK_FAIL=0
  local index kind status

  for index in "${!KINDS[@]}"; do
    kind="${KINDS[$index]}"
    status="${STATUSES[$index]}"
    case "$kind:$status" in
      probe:PASS) ((PROBE_PASS+=1)) ;;
      probe:FAIL) ((PROBE_FAIL+=1)) ;;
      functional:PASS) ((FUNCTIONAL_PASS+=1)) ;;
      functional:FAIL) ((FUNCTIONAL_FAIL+=1)) ;;
      benchmark:PASS) ((BENCHMARK_PASS+=1)) ;;
      benchmark:FAIL) ((BENCHMARK_FAIL+=1)) ;;
      *) echo "Invalid qualification case entry [$index]: $kind:$status" >&2; return 2 ;;
    esac
  done
}
