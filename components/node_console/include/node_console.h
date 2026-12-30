/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Interactive UART console for espbrew-node (router-style CLI).
 *
 * Built on the ESP-IDF `console` component: an esp_console REPL over the
 * board's console UART with `help`, TAB completion and history.  Commands
 * let an operator configure the board locally — Wi-Fi credentials, NVS
 * identity fields, log level, factory reset — without the phone app or the
 * cluster API.  The existing SoftAP/BLE provisioning transports are kept
 * untouched; see Kconfig.projbuild for the command set and the feature gate
 * (CONFIG_FEA_UART_CONSOLE).
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialise the console and start the REPL task.
 *
 * Registers the command set (see Kconfig.projbuild) and spawns the
 * esp_console REPL over the active stdio driver (UART0 by default).  Call
 * ONCE from app_main, after flasher_net_init() (the Wi-Fi / node-info
 * commands query flasher_net state).  Non-fatal failures are logged and
 * reported; the node keeps running without the console.
 *
 * @return ESP_OK on success, an esp_err_t otherwise.
 */
esp_err_t node_console_start(void);

#ifdef __cplusplus
}
#endif