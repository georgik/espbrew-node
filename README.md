# espbrew-node

Network-attached USB flasher firmware for ESP32 boards, driven by the
[espbrew](https://github.com/georgik/espbrew-go) client over Ethernet.
Each node flashes, monitors, and restarts any ESP32 **target board** plugged
into its USB host port, and can self-update over the same API it serves.

**Naming:** *espbrew-node* = the network-attached flasher (this firmware);
*espbrew-target* = any ESP32 board plugged into the node's USB host port.

## Repository layout — one project per board, shared components

```
.
├── components/                  # shared, board-agnostic components
│   ├── flasher_net/             # Ethernet + HTTP/WS cluster API + flash job queue
│   │   └── main/system_update.c # /system self-update (ESP-IDF OTA)
│   ├── camera_server/           # espbrew camera API (Korvo-1 DVP cam; FEA_CAMERA-gated)
│   ├── led_state/               # onboard WS2812 status-LED state machine (FEA_LED-gated)
│   ├── esp-serial-flasher/      # vendored Espressif download-protocol library (+ patches)
│   └── usb_host_cdc_acm/        # vendored USB CDC-ACM host driver (+ patch)
├── boards/
│   ├── s31-coreboard/           # ESP32-S31 coreboard — RGMII Ethernet + Wi-Fi
│   ├── s31-korvo/               # ESP32-S31 Korvo-1 — Wi-Fi + camera, no Ethernet
│   ├── m5stack-unit-poe-p4/     # M5Stack Unit PoE-P4 — ESP32-P4, RMII + IP101GRI, no Wi-Fi
│   └── esp32-p4-function-ev-board/          # Espressif ESP32-P4 Function EV Board — RMII + IP101GRI, no Wi-Fi
├── tools/build.sh               # tools/build.sh <board>
├── tests/emu/run_tests.sh       # esp-emu behaviour battery (see Testing below)
└── .github/workflows/           # CI: build matrix + esp-emu behaviour tests
```

Each board folder is a **complete ESP-IDF project** that references the shared
components through `EXTRA_COMPONENT_DIRS`. The board's target and configuration
are pinned in its own `sdkconfig.defaults` — there is no shared sdkconfig to
switch, so "building the wrong board config" is structurally impossible.

## Building

Requires an ESP-IDF v6.3 toolchain (the `esp32s31` + `esp32p4` target support
lives on esp-idf master / v6.3-dev). Source the IDF export script, then:

```bash
tools/build.sh s31-coreboard     # or: s31-korvo, m5stack-unit-poe-p4, esp32-p4-function-ev-board
```

which is equivalent to:

```bash
idf.py -C boards/s31-coreboard \
    -DSDKCONFIG="$PWD/boards/s31-coreboard/sdkconfig" \
    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" \
    build
```

CI (`.github/workflows/build-boards.yml`) builds all four boards on every
push and uploads the images as artifacts.

## Board configurations

| Board | Chip | Transport | Camera | Status LED |
|-------|------|-----------|--------|------------|
| `s31-coreboard` | ESP32-S31 | RGMII Ethernet + Wi-Fi/SoftAP provisioning | no | WS2812 GPIO60 |
| `s31-korvo` | ESP32-S31 | Wi-Fi/SoftAP provisioning only | SC101IOT DVP | WS2812 GPIO37 |
| `m5stack-unit-poe-p4` | ESP32-P4 | RMII Ethernet (IP101GRI) + PoE; **no Wi-Fi** | no | discrete RGB (stubbed, `FEA_LED=n`) |
| `esp32-p4-function-ev-board` | ESP32-P4 | RMII Ethernet (IP101GRI, PHY_RST=GPIO54); **no Wi-Fi** | no (MIPI CSI not wired to `camera_server`) | 5 V power LED only (stubbed, `FEA_LED=n`) |

Board divergence is selected by Kconfig feature gates in the shared components
(`CONFIG_FEA_TRANSPORT_ETH`, `CONFIG_FEA_TRANSPORT_WIFI`, `CONFIG_FEA_CAMERA`,
`CONFIG_FEA_LED`, `CONFIG_FEA_ETH_INTERFACE_*`) — each board's
`sdkconfig.defaults` sets the combination it needs. Boards without a Wi-Fi
radio (ESP32-P4) compile the whole Wi-Fi/provisioning stack out.

### P4 notes (M5Stack Unit PoE-P4)

- RMII pin defaults are the ESP32-P4 EMAC defaults (`CONFIG_FEA_ETH_RMII_*`);
  verify against the board schematic and override in the board's
  `sdkconfig.defaults` if they differ.
- The USB host port wiring (USB-Serial-JTAG G24/25 vs OTG_FS G26/27) still
  needs hardware confirmation before target flashing works on this board.
- The status LED is a discrete NH-B2020RGBA RGB LED (not addressable);
  `CONFIG_FEA_LED=n` stubs `led_state` — plain-GPIO driving is future work.

### P4 Function EV board notes

- RMII pins match the ESP32-P4 EMAC defaults exactly (schematic v1.5.2); the
  board additionally wires the PHY reset to GPIO54
  (`CONFIG_FEA_ETH_RMII_PHY_RST_GPIO=54`).
- The USB-A host port sits on the **HS OTG** interface, whose PHY is dedicated
  (not GPIO-muxed) — `usb_host_install()` picks it up with no pin configuration,
  so the Unit PoE's G24/25-vs-G26/27 question does not apply here.
- PSRAM is in-package (16/32 MB OPI/HPI variants); the IDF detects it at
  runtime with `CONFIG_SPIRAM=y`.

## Driving a node with espbrew

```bash
export ESPBREW_CLUSTER=http://<node-ip>
espbrew flash --cluster http://<node-ip>          # flash a board on the USB host port
espbrew target reset --cluster http://<node-ip>   # restart the attached target
espbrew flash --cluster http://<node-ip>/system   # self-update the node (SINGLE app image, not a merged bin)
espbrew monitor --cluster http://<node-ip> --reset --duration 15   # stream the target console
```

Note: the `--cluster` URL must NOT have a trailing slash (the client builds
`<base>/api/v1/...` and a double slash 404s). The `/system` self-update endpoint
accepts a **single app image** (`boards/<b>/build/espbrew_node_<b>.bin`) — a merged
flash image is classified "non-app" and silently no-op'd.

### UART console

Every board also runs an interactive router-style console on its console UART
(`CONFIG_FEA_UART_CONSOLE=y`; connect with `picocom -b 115200 <port>`, exit
`Ctrl-A Ctrl-X`): `help` (compact two-column listing), `node-info`,
`wifi-status/scan/connect/forget` + multi-network roaming profiles
(`wifi-add/list/select/del`, auto-rotation after repeated failed joins),
`nvs-list/get/set/erase`, `log-level`, `factory-reset --force`, `reboot`.
It complements the phone-app provisioning (SoftAP/BLE) — both write the same
credential store. Details: `wiki/uart-console.md`.

### Node status API

`GET /system/api/v1/system/status` reports firmware version, partitions, OTA
state, job state, plus `uptime_s` and `last_reset_reason` — a panic reboot
shows `last_reset_reason: "panic"`, so crash loops are visible over HTTP
without the UART cable.

### Remote monitor

The node exposes `GET /api/v1/monitor/{device}` as a WebSocket endpoint that
streams the attached target's console (the same bytes that feed `/targetlogs`)
to `espbrew monitor --cluster`. Protocol: server sends JSON frames
`{type: monitor_start|data|ping|error|reset_complete|exit}` (`data` is
base64); the client may send `{"type":"reset"}` / `{"type":"close"}`. Only one
monitor session at a time, and it is mutually exclusive with flashing — the
node refuses a flash while a monitor streams and vice versa. A 5 s liveness
ping detects silently-vanished clients so a session never leaks.

The node serves a web UI at `/` — status, target status, a **Restart target**
button, a **Reset node** button (reboots the node itself, e.g. to recover from a
bad state), live logs, and a **Device identity** form for editing what the node
advertises (below) — plus the full HTTP + WebSocket flash API. See the README of
the original single-board repo for the complete API reference and the vendored
component patches.

### Device identity (what the node advertises)

`GET /api/v1/devices` advertises the target the node relays over USB
(`device_id`, `chip_type`, `board_model`, `vid`/`pid`, `node_id`, `tags`,
`aliases`). These are seeded from the board's `CONFIG_ESPBREW_DEVICE_*` Kconfig
defaults but are **mutable at runtime** — edit them in the web UI's *Device
identity* form, or:

```bash
curl -X POST http://<node-ip>/api/v1/devices \
  -H 'Content-Type: application/json' \
  -d '{"chip_type":"esp32s3","board_model":"M5Stack Atom S3"}'
```

Changes are persisted to NVS and survive a reboot (no reflash), so you can
re-target a node in the field when you swap the board on its USB host port and
the espbrew client / AI agents see the chip that is actually attached. The flash
path auto-detects the target chip at runtime; these fields are for client-side
selection/display. Reboot the node itself with `POST /api/v1/node/restart` (or
the **Reset node** button).

## Testing with esp-emu

`tests/emu/run_tests.sh` boots a board's merged image in
[esp-emu](https://github.com/espressif/esp-emulator) and asserts the firmware's
observable behaviour — boot banner, Ethernet link + DHCP, the HTTP API
(`/api/v1/devices`, `/logs`, `/targetlogs`, the web UI), the target-reset error
path, and the whole `/system` self-update contract (staging, error paths,
corrupt-image rejection, full self-OTA with reboot). The emulator's Ethernet
MAC is modelled on ESP32-S31 and ESP32-P4, and user-mode networking +
`hostfwd` expose the node's HTTP server to plain `curl`.

```bash
# full battery against a local ESP-IDF:
tests/emu/run_tests.sh --board s31-coreboard --idf-path ~/projects/esp-idf
# all three battery boards (korvo is UART-only: no Ethernet, provisioning
# mode; m5stack-unit-poe-p4 is excluded — its rev v1.x P4 silicon is refused by
# esp-emu's rev 3.x ROM, see tests/emu/run_tests.sh):
tests/emu/run_tests.sh --boards s31-coreboard,esp32-p4-function-ev-board,s31-korvo \
    --idf-path ~/projects/esp-idf
```

Not covered: flashing an espbrew-target over the USB host port — the emulator
does not model the USB host path, so target flashing stays hardware-only.
The Unit PoE-P4 board is likewise hardware-only for now: its boards ship
ESP32-P4 rev v1.x silicon and esp-emu's embedded P4 ROM refuses rev<3.0
images; re-add it to the battery once M5Stack ships rev>=3.0 silicon.
CI (`.github/workflows/build-boards.yml`, `emu-tests` job with `needs: build`)
runs the battery for every board after the build matrix is green, modelled on
esp-emulator's own release-smoke workflow.

## License

Apache-2.0. The vendored `esp-serial-flasher` component retains its own
Espressif license (see `components/esp-serial-flasher/LICENSE`).