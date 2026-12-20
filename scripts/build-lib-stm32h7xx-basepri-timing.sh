#!/usr/bin/env bash
set -Eeuo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="$ROOT_DIR/examples/hardrt_h755_basepri_timing"
SAMPLES=10000
DO_FLASH=1

usage() {
  cat <<'USAGE'
Usage: scripts/build-lib-stm32h7xx-basepri-timing.sh [options]

Options:
  --samples N    Positive integer; measured samples in each of 3 modes (default: 10000).
  --no-flash     Cross-build only, no hardware access.
  -h, --help    Show this help.

Diagnostic-only H755 BASEPRI latency fixture:
  low_unmasked: priority below ceiling, no BASEPRI mask.
  low_masked:   same low-priority IRQ masked during 128 work iterations.
  high_masked:  priority above ceiling, not blocked by BASEPRI.
USAGE
}
while [[ $# -gt 0 ]]; do
  case "$1" in
    --samples) SAMPLES="$2"; shift 2 ;;
    --no-flash) DO_FLASH=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unsupported option: $1" >&2; usage >&2; exit 2 ;;
  esac
done
[[ "$SAMPLES" =~ ^[0-9]+$ ]] && (( SAMPLES > 0 )) ||
  { echo "Samples must be a positive integer" >&2; exit 2; }

"$ROOT_DIR/scripts/build-lib-stm32h7xx.sh" \
  --hardrt "$ROOT_DIR" \
  --app "$APP_DIR" \
  --build-type Release \
  --hardrt-cmake-arg "-DHARDRT_TIMING_PROFILE=none" \
  --app-cmake-arg "-DHARDRT_MASKING_SAMPLES=$SAMPLES"

ELF="$APP_DIR/build-cortex_m/hardrt_h755_basepri_timing.elf"
[[ -s "$ELF" ]] || { echo "[FAIL] BASEPRI timing ELF missing: $ELF" >&2; exit 1; }

if (( DO_FLASH )); then
  openocd -s /usr/share/openocd/scripts \
    -f "$ROOT_DIR/scripts/openocd_h755_clean.cfg" \
    -c "init; reset halt; stm32h7x mass_erase 0; stm32h7x mass_erase 1; program $ELF verify; reset halt; shutdown"
else
  echo "[INFO] --no-flash selected; ARM firmware built only."
fi

cat <<EOF

The unified qualification runner automatically manages OpenOCD and GDB:
  ./scripts/stm32_manual_test_full.sh /path/to/STM32CubeH7 --only masking
EOF
