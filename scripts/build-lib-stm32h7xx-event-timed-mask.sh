#!/usr/bin/env bash
set -Eeuo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="$ROOT_DIR/examples/hardrt_h755_event_timeout_masked"
WAITERS=1
SAMPLES=10000
ORDER=fifo
DO_FLASH=1

usage() {
  cat <<'USAGE'
Usage: scripts/build-lib-stm32h7xx-event-timed-mask.sh [options]

Options:
  --waiters N     Actual timed waiters: 1, 8, 16 or 32 (default: 1).
  --samples N     Positive sample count for each flash (default: 10000).
  --order MODE    fifo (equal deadlines) or adverse (reverse deadline order).
  --no-flash      Build only.
  -h, --help     Display this help.

Diagnostic-only image: time the inside-critical interval of
hrt_event_set_from_isr() waking N blocked timed event waiters.
Each wake must remove its own entry from the static delta queue.
This is NOT a WCET or edge-to-edge interrupt masking bound.
USAGE
}
while [[ $# -gt 0 ]]; do
  case "$1" in
    --waiters) WAITERS="$2"; shift 2 ;;
    --samples) SAMPLES="$2"; shift 2 ;;
    --order) ORDER="$2"; shift 2 ;;
    --no-flash) DO_FLASH=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unsupported option: $1" >&2; usage >&2; exit 2 ;;
  esac
done
case "$WAITERS" in 1|8|16|32) ;; *) echo "Waiters must be 1|8|16|32" >&2; exit 2;; esac
case "$ORDER" in fifo) ADVERSE=0 ;; adverse) ADVERSE=1 ;;
  *) echo "Order must be fifo|adverse" >&2; exit 2 ;;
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
  --app-cmake-arg "-DHRT_EVENT_TIMED_WAITERS=$WAITERS" \
  --app-cmake-arg "-DHRT_EVENT_TIMED_SAMPLES=$SAMPLES" \
  --app-cmake-arg "-DHRT_EVENT_TIMED_ADVERSE_ORDER=$ADVERSE"

ELF="$APP_DIR/build-cortex_m/hardrt_h755_event_timeout_masked.elf"
[[ -s "$ELF" ]] || { echo "[FAIL] Event masked-timing ELF missing: $ELF" >&2; exit 1; }

if (( DO_FLASH )); then
  openocd -s /usr/share/openocd/scripts \
    -f "$ROOT_DIR/scripts/openocd_h755_clean.cfg" \
    -c "init; reset halt; stm32h7x mass_erase 0; stm32h7x mass_erase 1; program $ELF verify; reset halt; shutdown"
else
  echo "[INFO] --no-flash selected; ARM firmware built only."
fi

cat <<EOF

The unified qualification runner automatically manages OpenOCD and GDB:
  ./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --only event-timed
  ./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --only event-timed-deep
EOF
