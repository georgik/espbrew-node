#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# esp-emu behaviour battery for the espbrew-node firmware.
#
# Builds a board, merges its flash image, boots it in esp-emu and asserts the
# firmware's externally observable behaviour: the boot banner, the HTTP API the
# espbrew client drives (/api/v1/devices, /logs, /targetlogs, the web UI), the
# target-reset error path with no target attached, and the /system self-update
# (OTA) contract — staging, error paths, corrupt-image rejection and a full
# self-OTA with reboot.
#
# What this battery CANNOT cover: flashing an espbrew-target over the USB host
# port.  esp-emu does not emulate the USB host path, so target flashing stays
# a hardware-only concern.
#
# Usage:
#   tests/emu/run_tests.sh [--board NAME | --boards LIST]
#                          [--esp-emu PATH] [--idf-path DIR | --idf-docker IMAGE]
#                          [--merged PATH] [--timeout SECS] [--boot-timeout SECS]
#                          [--out DIR] [--skip-build]
#
# m5stack-unit-poe-p4 is deliberately NOT in this battery: its boards ship ESP32-P4
# rev v1.x silicon (images built with CONFIG_ESP32P4_SELECTS_REV_LESS_V3) and
# esp-emu's embedded P4 ROM is the eco5 (rev 3.x) ROM, which refuses such
# images at startup.  Re-add it once M5Stack ships rev>=3.0 silicon.
#
# Boards:
#   s31-coreboard  ESP32-S31, RGMII Ethernet   — full battery over HTTP
#   esp32-p4-function-ev-board ESP32-P4,  RMII Ethernet    — full battery over HTTP
#   s31-korvo      ESP32-S31, no Ethernet      — UART-only (Wi-Fi provisioning
#                   mode; the node has no IP to serve HTTP until provisioned)
#
# Networking: esp-emu's user-mode backend gives the firmware a DHCP lease over
# its emulated EMAC (works on ESP32, ESP32-P4 and ESP32-S31) and hostfwd maps
# a host port to the node's :80, so every HTTP test is a plain curl.
#
# IDF backend: --idf-path DIR sources DIR/export.sh; --idf-docker IMAGE runs
# the build inside the container (default espressif/idf:latest).  --skip-build
# reuses the existing build/ trees; --merged PATH skips the IDF entirely and
# boots a pre-merged image.
#
# Pass = the final RESULT_SUMMARY line reports failed=0.  Exit 0 only when at
# least one test ran and none failed; usage errors exit 2.
#
# Needs: esp-emu (https://github.com/espressif/esp-emulator), curl, an ESP-IDF
# backend (unless --merged).  Modelled on esp-emulator's test_apps/run_smoke.sh.

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"

EMU="${ESP_EMU:-esp-emu}"
IMAGE=""
IDF_DIR=""
MERGED_OVERRIDE=""
TIMEOUT=600          # esp-emu --timeout per board run
BOOT_TIMEOUT=240     # seconds to wait for the boot banner
HTTP_TIMEOUT=30      # curl --max-time per request
OUT="$PWD/out-emu"
SKIP_BUILD=false
BOARDS=""

usage() { sed -n '3,47p' "$0" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --board)        BOARDS="$2"; shift 2 ;;
        --boards)       BOARDS="${2//,/ }"; shift 2 ;;
        --esp-emu)      EMU="$2"; shift 2 ;;
        --idf-path)     IDF_DIR="$2"; IMAGE=""; shift 2 ;;
        --idf-docker)   IMAGE="$2"; IDF_DIR=""; shift 2 ;;
        --merged)       MERGED_OVERRIDE="$2"; shift 2 ;;
        --timeout)      TIMEOUT="$2"; shift 2 ;;
        --boot-timeout) BOOT_TIMEOUT="$2"; shift 2 ;;
        --out)          OUT="$2"; shift 2 ;;
        --skip-build)   SKIP_BUILD=true; shift ;;
        -h|--help)      usage; exit 0 ;;
        *) echo "error: unknown argument: $1" >&2; exit 2 ;;
    esac
done

# ── board table ────────────────────────────────────────────────────────────
# name:chip:transport  (transport: eth = HTTP battery, prov = UART-only)
board_spec() {
    case "$1" in
        s31-coreboard)  echo "esp32s31:eth" ;;
        esp32-p4-function-ev-board) echo "esp32p4:eth" ;;
        s31-korvo)      echo "esp32s31:prov" ;;
        *) return 1 ;;
    esac
}

if [[ -z "$BOARDS" ]]; then BOARDS="s31-coreboard"; fi
for b in $BOARDS; do
    board_spec "$b" >/dev/null || {
        echo "error: unknown board '$b' (valid: s31-coreboard, m5stack-unit-poe-p4, esp32-p4-function-ev-board, s31-korvo)" >&2
        exit 2
    }
done

if [[ -z "$MERGED_OVERRIDE" && -z "$IMAGE" && -z "$IDF_DIR" && "$SKIP_BUILD" != true ]]; then
    IMAGE="espressif/idf:latest"
fi
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"

# Run a command line against the IDF backend: docker container or sourced IDF.
idf() {
    if [[ -n "$IMAGE" ]]; then
        docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp \
            -v "$ROOT:$ROOT" -w "$ROOT" "$IMAGE" bash -c "$1"
    else
        bash -c "source '$IDF_DIR/export.sh' >/dev/null && $1"
    fi
}

command -v curl >/dev/null || { echo "error: curl not found" >&2; exit 2; }
if [[ -z "$MERGED_OVERRIDE" ]]; then
    command -v "$EMU" >/dev/null 2>&1 || { echo "error: esp-emu not found: $EMU" >&2; exit 2; }
    if [[ -n "$IMAGE" ]]; then
        command -v docker >/dev/null 2>&1 || { echo "error: docker not found; pass --idf-path DIR" >&2; exit 2; }
        docker info >/dev/null 2>&1 || { echo "error: cannot talk to the docker daemon" >&2; exit 2; }
    elif [[ -n "$IDF_DIR" && ! -f "$IDF_DIR/export.sh" ]]; then
        echo "error: no export.sh in '$IDF_DIR'" >&2; exit 2
    fi
fi

TOTAL_PASS=0; TOTAL_FAIL=0; TOTAL_SKIP=0; BOARDS_RAN=0

# ── helpers ────────────────────────────────────────────────────────────────
PASS=0; FAIL=0; SKIP=0

run_test() { # run_test NAME FUNCTION [args...]
    local name="$1"; shift
    local log="$BOARD_DIR/$name.log"
    # Subshell: a test that crashes (unbound variable, signal) fails only
    # itself, never the whole battery.
    if ( "$@" >"$log" 2>&1 ); then
        echo "  PASS  $name"
        PASS=$((PASS + 1))
    else
        echo "  FAIL  $name  (see $log)"
        FAIL=$((FAIL + 1))
    fi
}

skip_test() { # skip_test NAME REASON
    echo "  SKIP  $1 ($2)"
    SKIP=$((SKIP + 1))
}

wait_for() { # wait_for DEADLINE_S COMMAND...
    local deadline="$1"; shift
    local end=$(( $(date +%s) + deadline ))
    while (( $(date +%s) < end )); do
        if "$@" >/dev/null 2>&1; then return 0; fi
        sleep 2
    done
    return 1
}

# Poll the node's HTTP API until it answers (used after boot / after reboot).
wait_http() { # wait_http DEADLINE_S
    local deadline="$1"
    local end=$(( $(date +%s) + deadline ))
    while (( $(date +%s) < end )); do
        if curl -fsS --max-time 10 "http://127.0.0.1:$PORT/api/v1/devices" >/dev/null 2>&1; then
            return 0
        fi
        sleep 2
    done
    return 1
}

http_get() { curl -fsS --max-time "$HTTP_TIMEOUT" "http://127.0.0.1:$PORT$1"; }
http_code() { curl -s -o /dev/null -w '%{http_code}' --max-time "$HTTP_TIMEOUT" "http://127.0.0.1:$PORT$1"; }

sys_status() { curl -fsS --max-time "$HTTP_TIMEOUT" "http://127.0.0.1:$PORT/system/api/v1/system/status"; }

# Poll predicates (functions, not bash -c strings — no quoting traps).
sys_status_has() { # sys_status_has STATE  — true when job_status == STATE
    sys_status 2>/dev/null | grep -q "\"job_status\":\"$1\""
}
banner_count_ge() { # banner_count_ge PATTERN N  — true when UART log has N matches
    local n
    n="$(grep -c "$1" "$EMU_LOG" || true)"
    (( n >= "$2" ))
}
sys_upload() { # sys_upload FILE -> file_id
    local resp fid
    resp="$(curl -fsS --max-time 300 -F "file=@$1;filename=img.bin" \
              "http://127.0.0.1:$PORT/system/api/v1/flash/upload")" || return 1
    fid="$(printf '%s' "$resp" | sed -n 's/.*"file_id":"\([^"]*\)".*/\1/p')"
    [[ -n "$fid" ]] || { echo "no file_id in upload response: $resp"; return 1; }
    printf '%s' "$fid"
}
sys_submit() { # sys_submit FILE_ID
    curl -fsS --max-time 30 -X POST -H 'Content-Type: application/json' \
        -d "{\"file_id\":\"$1\"}" "http://127.0.0.1:$PORT/system/api/v1/flash"
}

# ── test cases (eth transport) ─────────────────────────────────────────────

test_boot_banner() {
    grep -q "=== espbrew-node" "$EMU_LOG" || { echo "no boot banner in $EMU_LOG"; return 1; }
    grep -q "ready. flash the target with:" "$EMU_LOG" || { echo "app_main did not finish"; return 1; }
}

test_http_server_up() {
    grep -q "HTTP server up on port 80" "$EMU_LOG" || { echo "httpd never started"; return 1; }
}

test_devices_endpoint() {
    local body
    body="$(http_get /api/v1/devices)" || { echo "GET /api/v1/devices failed"; return 1; }
    echo "$body"
    echo "$body" | grep -q '"device_id"'         || { echo "no device_id"; return 1; }
    echo "$body" | grep -q '"target_connected"'  || { echo "no target_connected"; return 1; }
    echo "$body" | grep -q '"firmware_version"'  || { echo "no firmware_version"; return 1; }
}

test_web_ui() {
    local body
    body="$(http_get /)" || { echo "GET / failed"; return 1; }
    echo "$body" | grep -qi '<!DOCTYPE html>' || { echo "not HTML"; return 1; }
}

test_log_endpoints() {
    [[ "$(http_code /logs)" == 200 ]]       || { echo "/logs not 200"; return 1; }
    [[ "$(http_code /targetlogs)" == 200 ]] || { echo "/targetlogs not 200"; return 1; }
    [[ "$(http_code /c3logs)" == 200 ]]     || { echo "/c3logs not 200"; return 1; }
}

test_target_reset_no_target() {
    # No espbrew-target is attached in emulation: the worker must report the
    # failure as JSON, not crash or hang the node.
    local code body
    code="$(curl -s -o "$BOARD_DIR/reset_body" -w '%{http_code}' -X POST \
             --max-time 60 "http://127.0.0.1:$PORT/api/v1/target/reset")" \
        || { echo "POST /api/v1/target/reset failed"; return 1; }
    body="$(cat "$BOARD_DIR/reset_body")"
    echo "HTTP $code: $body"
    { [[ "$code" == 5* ]] && echo "$body" | grep -q "target reset failed"; } \
        || { echo "expected a 5xx 'target reset failed', got $code: $body"; return 1; }
    # The node must still be alive afterwards.
    wait_http 30 || { echo "node dead after reset attempt"; return 1; }
}

test_upload_stage() {
    # Stage a small blob through the root flash API (the espbrew upload path).
    head -c 4096 /dev/urandom > "$BOARD_DIR/blob.bin"
    local resp
    resp="$(curl -fsS --max-time 60 -F "file=@$BOARD_DIR/blob.bin;filename=blob.bin" \
             "http://127.0.0.1:$PORT/api/v1/flash/upload")" \
        || { echo "POST /api/v1/flash/upload failed"; return 1; }
    echo "$resp"
    echo "$resp" | grep -q '"file_id"' || { echo "no file_id: $resp"; return 1; }
}

test_system_status_idle() {
    local body
    body="$(sys_status)" || { echo "status GET failed"; return 1; }
    echo "$body"
    echo "$body" | grep -q '"job_status":"idle"' || { echo "not idle: $body"; return 1; }
}

test_system_missing_file_id() {
    local code
    code="$(curl -s -o /dev/null -w '%{http_code}' --max-time 30 \
             -X POST -H 'Content-Type: application/json' -d '{}' \
             "http://127.0.0.1:$PORT/system/api/v1/flash")"
    echo "HTTP $code"
    [[ "$code" == 400 ]] || { echo "expected 400, got $code"; return 1; }
}

test_system_unknown_file_id() {
    local code body
    code="$(curl -s -o "$BOARD_DIR/unknown.log" -w '%{http_code}' --max-time 30 \
             -X POST -H 'Content-Type: application/json' -d '{"file_id":"deadbeef"}' \
             "http://127.0.0.1:$PORT/system/api/v1/flash")"
    body="$(cat "$BOARD_DIR/unknown.log")"
    echo "HTTP $code: $body"
    { [[ "$code" == 404 ]] && echo "$body" | grep -q "unknown file_id"; } \
        || { echo "expected 404 unknown file_id, got $code: $body"; return 1; }
}

test_system_nonapp_noop() {
    # A non-app image (no 0xE9 magic) is acknowledged as a successful no-op so
    # espbrew's multi-image flow proceeds to the app image (v1 scope).
    head -c 2048 /dev/urandom > "$BOARD_DIR/notapp.bin"
    local fid resp
    fid="$(sys_upload "$BOARD_DIR/notapp.bin")" || return 1
    resp="$(sys_submit "$fid")" || return 1
    echo "$resp"
    echo "$resp" | grep -q '"status":"pending"' || { echo "not pending: $resp"; return 1; }
    wait_for 60 sys_status_has done || { echo "no-op job never reached done"; return 1; }
}

test_system_truncated_image() {
    # First half of a valid app image: the header passes su_is_app_image(), but
    # esp_ota_end() must reject the incomplete image and the node must survive.
    local appbin="$BUILD_DIR/$APP_BASE.bin"
    local half
    half=$(( $(stat -f%z "$appbin" 2>/dev/null || stat -c%s "$appbin") / 2 ))
    head -c "$half" "$appbin" > "$BOARD_DIR/truncated.bin"
    local fid resp
    fid="$(sys_upload "$BOARD_DIR/truncated.bin")" || return 1
    resp="$(sys_submit "$fid")" || return 1
    echo "$resp"
    echo "$resp" | grep -q '"status":"pending"' || { echo "not pending: $resp"; return 1; }
    wait_for 180 sys_status_has failed || { echo "truncated image was not rejected"; return 1; }
    # Node must still serve HTTP.
    wait_http 30 || { echo "node dead after failed OTA"; return 1; }
}

test_system_ota_success() {
    # Full self-OTA: upload the real app image, submit, wait for the reboot,
    # then confirm the node is back and serving.
    local appbin="$BUILD_DIR/$APP_BASE.bin"
    local fid resp
    fid="$(sys_upload "$appbin")" || return 1
    resp="$(sys_submit "$fid")" || return 1
    echo "$resp"
    echo "$resp" | grep -q '"status":"pending"' || { echo "not pending: $resp"; return 1; }

    # The node reboots after staging the image.  Wait for a SECOND boot banner
    # in the same emulator log (the process survives resets).
    wait_for 300 banner_count_ge '=== espbrew-node' 2 \
        || { echo "node did not reboot after OTA"; return 1; }
    # Wait until the node is ready again and serving.
    wait_for "$BOOT_TIMEOUT" banner_count_ge 'ready. flash the target with:' 2 \
        || { echo "node did not finish booting after OTA reboot"; return 1; }
    wait_http "$BOOT_TIMEOUT" || { echo "node did not come back after OTA reboot"; return 1; }
    http_get /api/v1/devices | grep -q '"device_id"' || { echo "devices broken post-reboot"; return 1; }
}

# ── test cases (prov transport: korvo, UART-only) ──────────────────────────

test_prov_mode() {
    grep -Eq "SoftAP provisioning started|entering SoftAP provisioning|entering BLE provisioning|BLE provisioning started" "$EMU_LOG" \
        || { echo "provisioning mode never entered"; return 1; }
}

# UART console (components/node_console): the --inject sequence typed into the
# console during boot must have produced the expected outputs.  Runs on every
# board — the console is transport-independent (Wi-Fi boards additionally get
# the wifi-* commands; those are covered by the scripted esp-emu run, not here).
test_console() {
    grep -q "UART console up" "$EMU_LOG" \
        || { echo "console never came up"; return 1; }
    grep -q "node-info" "$EMU_LOG" \
        || { echo "help output did not list node-info"; return 1; }
    grep -q '"firmware_version"' "$EMU_LOG" \
        || { echo "node-info produced no device JSON"; return 1; }
    grep -q "ok: storage/emu-test" "$EMU_LOG" \
        || { echo "nvs-set storage emu-test failed"; return 1; }
    grep -q "emu-test = hello" "$EMU_LOG" \
        || { echo "nvs-get storage emu-test failed"; return 1; }
}

# ── board driver ───────────────────────────────────────────────────────────

run_board() {
    local board="$1"
    local spec chip transport
    spec="$(board_spec "$board")" || { echo "error: bad board $board" >&2; return 2; }
    chip="${spec%%:*}"; transport="${spec##*:}"

    BOARD_DIR="$OUT/$board"
    EMU_LOG="$BOARD_DIR/emu.log"
    BUILD_DIR="$ROOT/boards/$board/build"
    mkdir -p "$BOARD_DIR"
    : > "$EMU_LOG"

    echo "=== $board ($chip, $transport)"

    # 1. Build + merge ------------------------------------------------------
    local merged="$BOARD_DIR/merged.bin"
    if [[ -n "$MERGED_OVERRIDE" ]]; then
        merged="$MERGED_OVERRIDE"
        [[ -f "$merged" ]] || { echo "  FAIL  --merged: no such file: $merged"; TOTAL_FAIL=$((TOTAL_FAIL+1)); return; }
        APP_BASE="$(basename "${merged%.bin}")"
    else
        if [[ "$SKIP_BUILD" != true ]]; then
            echo "  building..."
            if ! idf "rm -f '$ROOT/boards/$board/sdkconfig' && \
                      idf.py -C '$ROOT/boards/$board' \
                        -DSDKCONFIG='$ROOT/boards/$board/sdkconfig' \
                        -DSDKCONFIG_DEFAULTS=sdkconfig.defaults \
                        build > '$BOARD_DIR/build.log' 2>&1"; then
                echo "  FAIL  build (see $BOARD_DIR/build.log)"
                tail -20 "$BOARD_DIR/build.log" 2>/dev/null
                TOTAL_FAIL=$((TOTAL_FAIL + 1))
                return
            fi
        fi
        echo "  merging..."
        if ! idf "idf.py -C '$ROOT/boards/$board' \
                    -DSDKCONFIG='$ROOT/boards/$board/sdkconfig' \
                    -DSDKCONFIG_DEFAULTS=sdkconfig.defaults \
                    merge-bin -o '$merged' >> '$BOARD_DIR/build.log' 2>&1"; then
            echo "  FAIL  merge-bin (see $BOARD_DIR/build.log)"
            tail -20 "$BOARD_DIR/build.log" 2>/dev/null
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
            return
        fi
        if [[ ! -f "$BUILD_DIR/flasher_args.json" ]]; then
            echo "  FAIL  --skip-build but no build tree in $BUILD_DIR"
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
            return
        fi
        APP_BASE="$(basename "$(ls "$BUILD_DIR"/*.elf | head -1)" .elf)"
    fi

    # 2. Boot in esp-emu ----------------------------------------------------
    local port_idx
    port_idx="$(printf '%s\n' $BOARDS | grep -n "^$board$" | cut -d: -f1)"
    local PORT=$(( 18080 + port_idx ))
    local net="user"
    [[ "$transport" == eth ]] && net="user,hostfwd=tcp::$PORT-:80"

    echo "  running esp-emu (port $PORT, timeout ${TIMEOUT}s)..."
    local emu_args=(--chip "$chip" --firmware "$merged" --net "$net" --timeout "${TIMEOUT}s")
    [[ -f "$BUILD_DIR/$APP_BASE.elf" ]] && emu_args+=(--elf "$BUILD_DIR/$APP_BASE.elf")

    # Console battery (components/node_console): type a fixed command sequence
    # into the UART console.  Each --inject fires once, paired positionally
    # with the --inject-on trigger string in the UART TX stream.  The sequence
    # is board-independent: help -> node-info -> nvs-set -> nvs-get.
    emu_args+=(
        --inject-on "UART console up"   --inject "help\n"
        --inject-on "nvs-erase"         --inject "node-info\n"
        --inject-on "firmware_version"  --inject "nvs-set storage emu-test hello\n"
        --inject-on "emu-test = hello"  --inject "nvs-get storage emu-test\n"
    )

    "$EMU" "${emu_args[@]}" >> "$EMU_LOG" 2>&1 &
    local emu_pid=$!
    trap 'kill "$emu_pid" 2>/dev/null || true' RETURN

    # 3. Wait for boot ------------------------------------------------------
    if ! wait_for "$BOOT_TIMEOUT" grep -q "ready. flash the target with:" "$EMU_LOG"; then
        echo "  FAIL  boot (no ready banner within ${BOOT_TIMEOUT}s; see $EMU_LOG)"
        tail -30 "$EMU_LOG"
        kill "$emu_pid" 2>/dev/null || true; wait "$emu_pid" 2>/dev/null || true
        trap - RETURN
        TOTAL_FAIL=$((TOTAL_FAIL + 1))
        return
    fi
    echo "  boot banner seen"

    # 4. Tests ---------------------------------------------------------------
    PASS=0; FAIL=0; SKIP=0
    run_test boot_banner      test_boot_banner
    run_test http_server_up   test_http_server_up
    run_test console          test_console

    if [[ "$transport" == eth ]]; then
        wait_http 90 || echo "  note: /api/v1/devices not reachable (Ethernet link up?)"
        run_test devices              test_devices_endpoint
        run_test web_ui               test_web_ui
        run_test log_endpoints        test_log_endpoints
        run_test target_reset         test_target_reset_no_target
        run_test upload_stage         test_upload_stage
        run_test system_status        test_system_status_idle
        run_test system_missing_fid   test_system_missing_file_id
        run_test system_unknown_fid   test_system_unknown_file_id
        run_test system_nonapp        test_system_nonapp_noop
        run_test system_truncated     test_system_truncated_image
        run_test system_ota           test_system_ota_success
    else
        run_test prov_mode      test_prov_mode
        skip_test http_api "no transport IP in provisioning mode (UART-only board)"
    fi

    # 5. Stop the emulator ---------------------------------------------------
    kill "$emu_pid" 2>/dev/null || true
    wait "$emu_pid" 2>/dev/null || true
    trap - RETURN

    echo "  --- $board: passed=$PASS failed=$FAIL skipped=$SKIP"
    echo "RESULT_SUMMARY: board=$board passed=$PASS failed=$FAIL skipped=$SKIP"
    TOTAL_PASS=$((TOTAL_PASS + PASS)); TOTAL_FAIL=$((TOTAL_FAIL + FAIL)); TOTAL_SKIP=$((TOTAL_SKIP + SKIP))
    BOARDS_RAN=$((BOARDS_RAN + 1))
}

for board in $BOARDS; do
    run_board "$board"
done

echo
echo "RESULT_SUMMARY: boards_ran=$BOARDS_RAN passed=$TOTAL_PASS failed=$TOTAL_FAIL skipped=$TOTAL_SKIP"
if (( BOARDS_RAN == 0 )); then exit 1; fi
if (( TOTAL_FAIL > 0 )); then exit 1; fi
exit 0