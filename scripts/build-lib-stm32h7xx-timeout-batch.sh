#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -Eeuo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="$ROOT_DIR/examples/hardrt_h755_timeout_batch"
WAITERS=1
SAMPLES=10000
PRIMITIVE=sem
DO_FLASH=1

usage() {
  cat <<'USAGE'
Usage: scripts/build-lib-stm32h7xx-timeout-batch.sh [options]

Options:
  --waiters N       1, 8, 16, 32 actual timed waiters (default: 1).
  --samples N       Positive tick/expiry samples (default: 10000).
  --primitive MODE  sem or mutex (default: sem).
  --no-flash        Cross-build only.
  -h, --help        Display help.

The mutex workload holds a mutex in a priority-2 owner while priority-0
timed waiters donate priority; on every software NVIC tick, all K timeouts
withdraw donation. No peripheral timer is configured. This is diagnostic
BASEPRI window evidence, NOT WCET.
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --waiters) WAITERS="$2"; shift 2 ;;
    --samples) SAMPLES="$2"; shift 2 ;;
    --primitive) PRIMITIVE="$2"; shift 2 ;;
    --no-flash) DO_FLASH=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unsupported option: $1" >&2; usage >&2; exit 2 ;;
  esac
done
case "$WAITERS" in 1|8|16|32) ;; *) echo "Waiters must be 1|8|16|32" >&2; exit 2;; esac
case "$PRIMITIVE" in sem) MUTEX=0 ;; mutex) MUTEX=1 ;;
  *) echo "Primitive must be sem|mutex" >&2; exit 2 ;;
esac
[[ "$SAMPLES" =~ ^[0-9]+$ ]] && (( SAMPLES > 0 )) ||
  { echo "Samples must be a positive integer" >&2; exit 2; }

TASK_CAPACITY=$((WAITERS + 1))
if (( TASK_CAPACITY < 4 )); then TASK_CAPACITY=4; fi

"$ROOT_DIR/scripts/build-lib-stm32h7xx.sh" \
  --hardrt "$ROOT_DIR" \
  --app "$APP_DIR" \
  --build-type Release \
  --hardrt-cmake-arg "-DHARDRT_TIMING_PROFILE=none" \
  --hardrt-cmake-arg "-DHARDRT_CORTEXM_CRIT_PROFILE=ON" \
  --hardrt-cmake-arg "-DHARDRT_CFG_MAX_TASKS=$TASK_CAPACITY" \
  --app-cmake-arg "-DHRT_TIMEOUT_BATCH_WAITERS=$WAITERS" \
  --app-cmake-arg "-DHRT_TIMEOUT_BATCH_SAMPLES=$SAMPLES" \
  --app-cmake-arg "-DHRT_TIMEOUT_BATCH_MUTEX=$MUTEX"

ELF="$APP_DIR/build-cortex_m/hardrt_h755_timeout_batch.elf"
[[ -s "$ELF" ]] || { echo "[FAIL] Timeout batch ELF missing: $ELF" >&2; exit 1; }

if (( DO_FLASH )); then
  openocd -s /usr/share/openocd/scripts \
    -f "$ROOT_DIR/scripts/openocd_h755_clean.cfg" \
    -c "init; reset halt; stm32h7x mass_erase 0; stm32h7x mass_erase 1; program $ELF verify; reset halt; shutdown"
else
  echo "[INFO] --no-flash selected; ARM firmware built only."
fi

cat <<EOF

The unified qualification runner manages OpenOCD and GDB:
  ./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --only timeout-batch-sem
  ./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --only timeout-batch-mutex
EOF
