#!/usr/bin/env bash
# Build one espbrew-node board.  Usage: tools/build.sh <board>
#   boards: s31-coreboard | s31-korvo | m5stack-unit-poe-p4 | esp32-p4-function-ev-board
#
# Each board folder is a self-contained ESP-IDF project with its target pinned
# in sdkconfig.defaults — there is no shared sdkconfig to switch.  Source the
# ESP-IDF export script first.
set -euo pipefail
BOARD="${1:-}"
case "$BOARD" in
    s31-coreboard|s31-korvo|m5stack-unit-poe-p4|esp32-p4-function-ev-board) ;;
    *) echo "usage: $0 <s31-coreboard|s31-korvo|m5stack-unit-poe-p4|esp32-p4-function-ev-board>" >&2; exit 2 ;;
esac
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
: "${IDF_PATH:?source the ESP-IDF export script first (export.sh)}"
# A stale generated sdkconfig would shadow sdkconfig.defaults (kconfig policy:
# "use sdkconfig"), so always start from the board's defaults.
rm -f "$ROOT/boards/$BOARD/sdkconfig"
idf.py -C "$ROOT/boards/$BOARD" \
    -DSDKCONFIG="$ROOT/boards/$BOARD/sdkconfig" \
    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" \
    build
