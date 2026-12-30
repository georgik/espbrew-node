/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Interactive UART console for espbrew-node — the router-style CLI.
 *
 * An esp_console REPL (linenoise + argtable3) on the board's console UART:
 * `help` lists the commands, TAB completes, arrow keys walk history.  The
 * commands that need cluster-stack state delegate to the flasher_net console
 * backend (flasher_net.h); everything else (NVS, log level, reboot) is
 * implemented here.
 *
 * Feature-gated by CONFIG_FEA_UART_CONSOLE (default y).  The `wifi-*`
 * commands are registered only on boards with CONFIG_FEA_TRANSPORT_WIFI;
 * the rest are available on every board, Ethernet-only nodes included.
 *
 * Design notes:
 *  - Output goes through printf() (VFS -> console UART).  esp_log output is
 *    redirected into the /logs ring buffer by flasher_net and echoed to the
 *    raw UART, so log lines may interleave with the prompt; use `log-level`
 *    to quiet them while typing.
 *  - `wifi-connect` stores credentials via esp_wifi_set_config(), the same
 *    driver NVS store the network_provisioning manager's successful joins
 *    land in — so console-joined credentials survive reboots exactly like
 *    phone-app-provisioned ones, and `wifi-forget` (esp_wifi_restore +
 *    reboot) returns the board to SoftAP/BLE provisioning mode.
 *  - `wifi-add/list/select/del` manage a multi-network profile store (NVS
 *    "wifi_profs", max 8): the node rotates to the next stored profile
 *    after 3 consecutive failed joins, so roaming between locations needs
 *    no re-provisioning (see flasher_net.c).
 *  - `help` is re-registered over the built-in command with a compact
 *    two-column listing (one line per command, <= 80 columns).
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_console.h"
#include "esp_system.h"
#include "esp_err.h"
#include "argtable3/argtable3.h"

#include "nvs.h"
#include "nvs_flash.h"

#include "node_console.h"
#include "flasher_net.h"

static const char *TAG = "node_console";

#define CONSOLE_PROMPT "espbrew> "

/* ─── node info ─────────────────────────────────────────────────────────── */

static int cmd_node_info(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char buf[1024];
    esp_err_t ret = flasher_net_console_node_info(buf, sizeof(buf));
    if (ret != ESP_OK) {
        printf("node-info failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("%s\n", buf);
    return 0;
}

/* ─── Wi-Fi commands (Wi-Fi boards only) ────────────────────────────────── */

#if defined(CONFIG_FEA_TRANSPORT_WIFI)

static int cmd_wifi_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char buf[512];
    esp_err_t ret = flasher_net_console_wifi_status(buf, sizeof(buf));
    if (ret != ESP_OK) {
        printf("wifi-status failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("%s", buf);
    return 0;
}

static int cmd_wifi_scan(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char buf[2048];
    printf("scanning... (blocking, a few seconds)\n");
    esp_err_t ret = flasher_net_console_wifi_scan(buf, sizeof(buf));
    if (ret != ESP_OK) {
        printf("wifi-scan failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("%s", buf);
    return 0;
}

static struct {
    struct arg_str *ssid;
    struct arg_str *password;
    struct arg_int *timeout;   /* seconds, optional */
    struct arg_end *end;
} wifi_connect_args;

static int cmd_wifi_connect(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&wifi_connect_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, wifi_connect_args.end, argv[0]);
        return 1;
    }
    const char *ssid = wifi_connect_args.ssid->sval[0];
    const char *pass = (wifi_connect_args.password->count > 0)
                       ? wifi_connect_args.password->sval[0] : NULL;
    uint32_t timeout_s = (wifi_connect_args.timeout->count > 0)
                         ? (uint32_t)wifi_connect_args.timeout->ival[0] : 20u;

    printf("joining '%s' (timeout %us)...\n", ssid, (unsigned)timeout_s);
    esp_err_t ret = flasher_net_console_wifi_connect(ssid, pass,
                                                     timeout_s * 1000u);
    if (ret == ESP_OK) {
        printf("connected\n");
        return 0;
    }
    if (ret == ESP_ERR_TIMEOUT) {
        printf("wifi-connect: timed out waiting for an IP "
               "(the node keeps retrying in the background)\n");
    } else {
        printf("wifi-connect failed: %s\n", esp_err_to_name(ret));
    }
    return 1;
}

static int cmd_wifi_forget(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("erasing Wi-Fi credentials and profiles, rebooting into "
           "provisioning mode...\n");
    esp_err_t ret = flasher_net_console_wifi_forget();
    if (ret != ESP_OK) {
        printf("wifi-forget failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    /* esp_wifi_forget reboots; not reached. */
    return 0;
}

/* ─── Wi-Fi profile store (multi-network roaming) ───────────────────────── */

static struct {
    struct arg_str *ssid;
    struct arg_str *password;
    struct arg_end *end;
} wifi_add_args;

static struct {
    struct arg_int *idx;
    struct arg_end *end;
} wifi_idx_args;

static int cmd_wifi_add(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&wifi_add_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, wifi_add_args.end, argv[0]);
        return 1;
    }
    const char *ssid = wifi_add_args.ssid->sval[0];
    const char *pass = (wifi_add_args.password->count > 0)
                       ? wifi_add_args.password->sval[0] : "";
    esp_err_t ret = flasher_net_console_wifi_profile_add(ssid, pass);
    if (ret != ESP_OK) {
        printf("wifi-add failed: %s\n", esp_err_to_name(ret));
        if (ret == ESP_ERR_NO_MEM) {
            printf("profile store is full (max 8) — wifi-del an entry first\n");
        }
        return 1;
    }
    printf("profile stored: '%s' (wifi-list to review)\n", ssid);
    return 0;
}

static int cmd_wifi_list(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char buf[1024];
    esp_err_t ret = flasher_net_console_wifi_profiles_list(buf, sizeof(buf));
    if (ret != ESP_OK) {
        printf("wifi-list failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("%s", buf);
    return 0;
}

static int cmd_wifi_select(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&wifi_idx_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, wifi_idx_args.end, argv[0]);
        return 1;
    }
    int idx = wifi_idx_args.idx->ival[0];
    printf("joining profile %d...\n", idx);
    esp_err_t ret = flasher_net_console_wifi_profile_select(idx);
    if (ret != ESP_OK) {
        printf("wifi-select failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("ok: profile %d is now the driver config; the node is joining it "
           "(wifi-status to watch)\n", idx);
    return 0;
}

static int cmd_wifi_del(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&wifi_idx_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, wifi_idx_args.end, argv[0]);
        return 1;
    }
    int idx = wifi_idx_args.idx->ival[0];
    esp_err_t ret = flasher_net_console_wifi_profile_del(idx);
    if (ret != ESP_OK) {
        printf("wifi-del failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("ok: profile %d deleted\n", idx);
    return 0;
}

#endif /* CONFIG_FEA_TRANSPORT_WIFI */

/* ─── NVS commands ──────────────────────────────────────────────────────── */

static struct {
    struct arg_str *namespace;
    struct arg_end *end;
} nvs_ns_args;

static struct {
    struct arg_str *namespace;
    struct arg_str *key;
    struct arg_end *end;
} nvs_key_args;

static struct {
    struct arg_str *namespace;
    struct arg_str *key;
    struct arg_str *value;
    struct arg_str *type;      /* str (default) | u32 | i32 */
    struct arg_end *end;
} nvs_set_args;

static int cmd_nvs_list(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&nvs_ns_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, nvs_ns_args.end, argv[0]);
        return 1;
    }
    const char *ns = nvs_ns_args.namespace->sval[0];

    nvs_handle_t h;
    esp_err_t ret = nvs_open(ns, NVS_READONLY, &h);
    if (ret != ESP_OK) {
        printf("nvs-list: cannot open namespace '%s': %s\n",
               ns, esp_err_to_name(ret));
        return 1;
    }

    printf("namespace '%s':\n", ns);
    nvs_iterator_t it = NULL;
    ret = nvs_entry_find_in_handle(h, NVS_TYPE_ANY, &it);
    if (ret == ESP_OK) {
        nvs_entry_info_t info;
        do {
            nvs_entry_info(it, &info);
            printf("  %-16s type=0x%02x\n", info.key, (unsigned)info.type);
        } while (nvs_entry_next(&it) == ESP_OK);
        nvs_release_iterator(it);
    } else if (ret != ESP_ERR_NVS_NOT_FOUND) {
        printf("  (iterator failed: %s)\n", esp_err_to_name(ret));
    }
    nvs_close(h);
    return 0;
}

static int cmd_nvs_get(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&nvs_key_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, nvs_key_args.end, argv[0]);
        return 1;
    }
    const char *ns = nvs_key_args.namespace->sval[0];
    const char *key = nvs_key_args.key->sval[0];

    nvs_handle_t h;
    esp_err_t ret = nvs_open(ns, NVS_READONLY, &h);
    if (ret != ESP_OK) {
        printf("nvs-get: cannot open namespace '%s': %s\n",
               ns, esp_err_to_name(ret));
        return 1;
    }

    /* Probe the value type: string first (the common case — in IDF 6.x the
     * NULL-buffer probe of nvs_get_str/nvs_get_blob returns ESP_OK and the
     * required length), then ints, then blob. */
    size_t len = 0;
    esp_err_t sret = nvs_get_str(h, key, NULL, &len);
    if (sret == ESP_OK && len > 0) {
        char *buf = malloc(len);
        if (buf == NULL) {
            nvs_close(h);
            printf("nvs-get: out of memory\n");
            return 1;
        }
        size_t rlen = len;
        if (nvs_get_str(h, key, buf, &rlen) == ESP_OK) {
            printf("%s = %s\n", key, buf);
        } else {
            printf("nvs-get '%s': read failed\n", key);
        }
        free(buf);
    } else if (sret == ESP_ERR_NVS_TYPE_MISMATCH) {
        /* Not a string: try the fixed-width types, then blob. */
        uint32_t u32;
        int32_t i32;
        if (nvs_get_u32(h, key, &u32) == ESP_OK) {
            printf("%s = %zu (u32)\n", key, (size_t)u32);
        } else if (nvs_get_i32(h, key, &i32) == ESP_OK) {
            printf("%s = %" PRId32 " (i32)\n", key, i32);
        } else {
            size_t blen = 0;
            if (nvs_get_blob(h, key, NULL, &blen) == ESP_OK && blen > 0) {
                uint8_t *blob = malloc(blen);
                if (blob != NULL) {
                    if (nvs_get_blob(h, key, blob, &blen) == ESP_OK) {
                        printf("%s = <blob, %zu bytes>:", key, blen);
                        for (size_t i = 0; i < blen && i < 32; i++) {
                            printf(" %02x", blob[i]);
                        }
                        if (blen > 32) printf(" ...");
                        printf("\n");
                    } else {
                        printf("nvs-get '%s': blob read failed\n", key);
                    }
                    free(blob);
                }
            } else {
                printf("nvs-get '%s': %s\n", key, esp_err_to_name(sret));
            }
        }
    } else {
        printf("nvs-get '%s': %s\n", key, esp_err_to_name(sret));
    }
    nvs_close(h);
    return 0;
}

static int cmd_nvs_set(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&nvs_set_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, nvs_set_args.end, argv[0]);
        return 1;
    }
    const char *ns = nvs_set_args.namespace->sval[0];
    const char *key = nvs_set_args.key->sval[0];
    const char *value = nvs_set_args.value->sval[0];
    const char *type = (nvs_set_args.type->count > 0)
                       ? nvs_set_args.type->sval[0] : "str";

    nvs_handle_t h;
    esp_err_t ret = nvs_open(ns, NVS_READWRITE, &h);
    if (ret != ESP_OK) {
        printf("nvs-set: cannot open namespace '%s': %s\n",
               ns, esp_err_to_name(ret));
        return 1;
    }

    if (strcmp(type, "str") == 0) {
        ret = nvs_set_str(h, key, value);
    } else if (strcmp(type, "u32") == 0) {
        char *endp = NULL;
        unsigned long v = strtoul(value, &endp, 0);
        if (endp == value || *endp != '\0' || v > 0xFFFFFFFFul) {
            printf("nvs-set: '%s' is not a valid u32\n", value);
            nvs_close(h);
            return 1;
        }
        ret = nvs_set_u32(h, key, (uint32_t)v);
    } else if (strcmp(type, "i32") == 0) {
        char *endp = NULL;
        long v = strtol(value, &endp, 0);
        if (endp == value || *endp != '\0') {
            printf("nvs-set: '%s' is not a valid i32\n", value);
            nvs_close(h);
            return 1;
        }
        ret = nvs_set_i32(h, key, (int32_t)v);
    } else {
        printf("nvs-set: type must be str, u32 or i32 (got '%s')\n", type);
        nvs_close(h);
        return 1;
    }

    if (ret == ESP_OK) {
        ret = nvs_commit(h);
    }
    nvs_close(h);
    if (ret != ESP_OK) {
        printf("nvs-set failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("ok: %s/%s = %s (%s)\n", ns, key, value, type);
    return 0;
}

static int cmd_nvs_erase(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&nvs_key_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, nvs_key_args.end, argv[0]);
        return 1;
    }
    const char *ns = nvs_key_args.namespace->sval[0];
    const char *key = nvs_key_args.key->sval[0];

    nvs_handle_t h;
    esp_err_t ret = nvs_open(ns, NVS_READWRITE, &h);
    if (ret != ESP_OK) {
        printf("nvs-erase: cannot open namespace '%s': %s\n",
               ns, esp_err_to_name(ret));
        return 1;
    }
    ret = nvs_erase_key(h, key);
    if (ret == ESP_OK) {
        ret = nvs_commit(h);
    }
    nvs_close(h);
    if (ret != ESP_OK) {
        printf("nvs-erase failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("ok: erased %s/%s\n", ns, key);
    return 0;
}

/* ─── maintenance commands ──────────────────────────────────────────────── */

static struct {
    struct arg_lit *force;
    struct arg_end *end;
} factory_reset_args;

static int cmd_factory_reset(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&factory_reset_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, factory_reset_args.end, argv[0]);
        return 1;
    }
    if (factory_reset_args.force->count == 0) {
        printf("refusing: 'factory-reset' wipes ALL NVS (Wi-Fi credentials,\n"
               "device identity, ...) and reboots.  Re-run with --force.\n");
        return 1;
    }
    printf("erasing NVS and rebooting...\n");
    esp_err_t ret = nvs_flash_erase();
    if (ret != ESP_OK) {
        printf("factory-reset: nvs_flash_erase failed: %s\n",
               esp_err_to_name(ret));
        return 1;
    }
    esp_restart();
    /* not reached */
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("rebooting...\n");
    esp_restart();
    /* not reached */
    return 0;
}

static struct {
    struct arg_str *tag;
    struct arg_str *level;
    struct arg_end *end;
} log_level_args;

static int cmd_log_level(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&log_level_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, log_level_args.end, argv[0]);
        return 1;
    }
    const char *tag = log_level_args.tag->sval[0];
    const char *level = log_level_args.level->sval[0];

    static const struct { const char *name; esp_log_level_t lvl; } names[] = {
        { "none",    ESP_LOG_NONE    },
        { "error",   ESP_LOG_ERROR   },
        { "warn",    ESP_LOG_WARN    },
        { "info",    ESP_LOG_INFO    },
        { "debug",   ESP_LOG_DEBUG   },
        { "verbose", ESP_LOG_VERBOSE },
    };

    esp_log_level_t lvl;
    bool found = false;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(names[i].name, level) == 0) {
            lvl = names[i].lvl;
            found = true;
            break;
        }
    }
    if (!found) {
        char *endp = NULL;
        long v = strtol(level, &endp, 10);
        if (endp != level && *endp == '\0' && v >= 0 && v <= ESP_LOG_VERBOSE) {
            lvl = (esp_log_level_t)v;
            found = true;
        }
    }
    if (!found) {
        printf("log-level: level must be none|error|warn|info|debug|verbose "
               "(or 0-5), got '%s'\n", level);
        return 1;
    }

    esp_log_level_set(tag, lvl);
    printf("ok: log level for '%s' set to %s\n", tag, level);
    return 0;
}

/* ─── registration / REPL ───────────────────────────────────────────────── */

/*
 * Command descriptor table: one entry per command, used BOTH for
 * esp_console_cmd_register() and for the compact `help` listing.  The help
 * output is one line per command, two columns (command + args | short
 * description), hard-capped at 80 columns so it fits old-style terminals.
 * Entries marked wifi_only are registered only on Wi-Fi boards.
 */
typedef struct {
    const char *name;
    const char *hint;        /* NULL when the command takes no arguments */
    const char *short_help;  /* one-line description, <= 39 chars */
    int (*func)(int argc, char **argv);
    bool wifi_only;
} console_cmd_t;

#if defined(CONFIG_FEA_TRANSPORT_WIFI)
#define WIFI_CMDS_VISIBLE true
#else
#define WIFI_CMDS_VISIBLE false
#endif

static int cmd_help(int argc, char **argv);   /* fwd: table below references it */

static const console_cmd_t s_cmds[] = {
    { "help",        NULL, "show this command list",
      cmd_help, false },
    { "node-info",   NULL, "identity, firmware, IP addresses",
      cmd_node_info, false },
#if defined(CONFIG_FEA_TRANSPORT_WIFI)
    { "wifi-status", NULL, "Wi-Fi status: SSID, IP, RSSI",
      cmd_wifi_status, true },
    { "wifi-scan",   NULL, "list nearby access points",
      cmd_wifi_scan, true },
    { "wifi-connect", "<ssid> [pass] [--timeout N]",
      "join a network, persist credentials",
      cmd_wifi_connect, true },
    { "wifi-add",    "<ssid> [password]",
      "store a network profile (roaming)",
      cmd_wifi_add, true },
    { "wifi-list",   NULL, "list stored Wi-Fi profiles",
      cmd_wifi_list, true },
    { "wifi-select", "<n>", "join the network of profile N",
      cmd_wifi_select, true },
    { "wifi-del",    "<n>", "delete stored profile N",
      cmd_wifi_del, true },
    { "wifi-forget", NULL, "erase Wi-Fi credentials, reboot",
      cmd_wifi_forget, true },
#endif
    { "nvs-list",    "<namespace>", "list keys of an NVS namespace",
      cmd_nvs_list, false },
    { "nvs-get",     "<namespace> <key>", "read a key from NVS",
      cmd_nvs_get, false },
    { "nvs-set",     "<ns> <key> <value> [-t type]",
      "write a key in NVS (str|u32|i32)",
      cmd_nvs_set, false },
    { "nvs-erase",   "<namespace> <key>", "erase a key from NVS",
      cmd_nvs_erase, false },
    { "log-level",   "<tag> <level>", "set log level for a tag (* = all)",
      cmd_log_level, false },
    { "factory-reset", "--force", "wipe all NVS and reboot",
      cmd_factory_reset, false },
    { "reboot",      NULL, "restart the node",
      cmd_reboot, false },
};

/* Compact help: replaces the built-in `help` (esp_console_cmd_register()
 * replaces same-name commands).  Two columns, <= 80 chars per line. */
#define HELP_COL1_MAX 40   /* command + args column cap */
#define HELP_LINE_MAX 80   /* hard line-width cap (old terminals) */

static int cmd_help(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    size_t col1 = 0;
    for (size_t i = 0; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        if (s_cmds[i].wifi_only && !WIFI_CMDS_VISIBLE) {
            continue;
        }
        size_t w = strlen(s_cmds[i].name);
        if (s_cmds[i].hint != NULL) {
            w += 1 + strlen(s_cmds[i].hint);
        }
        if (w > col1) {
            col1 = w;
        }
    }
    if (col1 > HELP_COL1_MAX) {
        col1 = HELP_COL1_MAX;
    }
    int col2 = HELP_LINE_MAX - 1 - (int)col1;

    printf("espbrew-node console — TAB completes, arrow keys walk history\n");
    printf("%-*s %s\n", (int)col1, "COMMAND", "DESCRIPTION");
    for (size_t i = 0; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        if (s_cmds[i].wifi_only && !WIFI_CMDS_VISIBLE) {
            continue;
        }
        char line[HELP_COL1_MAX + 1];
        if (s_cmds[i].hint != NULL) {
            snprintf(line, sizeof(line), "%s %s",
                     s_cmds[i].name, s_cmds[i].hint);
        } else {
            snprintf(line, sizeof(line), "%s", s_cmds[i].name);
        }
        printf("%-*.*s %.*s\n",
               (int)col1, (int)col1, line, col2, s_cmds[i].short_help);
    }
    return 0;
}

static void register_console_commands(void)
{
    for (size_t i = 0; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        if (s_cmds[i].wifi_only && !WIFI_CMDS_VISIBLE) {
            continue;
        }
        esp_console_cmd_t cmd = {
            .command = s_cmds[i].name,
            .help = s_cmds[i].short_help,
            .hint = s_cmds[i].hint,
            .func = s_cmds[i].func,
        };
        /* The "help" entry replaces the built-in command registered by
         * esp_console_new_repl_stdio() — esp_console_cmd_register() swaps
         * same-name commands (verified in console's commands.c). */
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
    }

    /* argtable3 argument definitions (static so arg_parse can reference them). */
    nvs_ns_args.namespace = arg_str1(NULL, NULL, "<namespace>", "NVS namespace");
    nvs_ns_args.end = arg_end(2);

    nvs_key_args.namespace = arg_str1(NULL, NULL, "<namespace>", "NVS namespace");
    nvs_key_args.key = arg_str1(NULL, NULL, "<key>", "NVS key");
    nvs_key_args.end = arg_end(2);

    nvs_set_args.namespace = arg_str1(NULL, NULL, "<namespace>", "NVS namespace");
    nvs_set_args.key = arg_str1(NULL, NULL, "<key>", "NVS key");
    nvs_set_args.value = arg_str1(NULL, NULL, "<value>", "value to store");
    nvs_set_args.type = arg_str0("t", "type", "str|u32|i32",
                                 "value type (default str)");
    nvs_set_args.end = arg_end(4);

    factory_reset_args.force = arg_lit0(NULL, "force",
                                        "confirm the destructive wipe");
    factory_reset_args.end = arg_end(1);

    log_level_args.tag = arg_str1(NULL, NULL, "<tag>",
                                  "log tag or * for all");
    log_level_args.level = arg_str1(NULL, NULL, "<level>",
                                    "none|error|warn|info|debug|verbose");
    log_level_args.end = arg_end(2);

#if defined(CONFIG_FEA_TRANSPORT_WIFI)
    wifi_connect_args.ssid = arg_str1(NULL, NULL, "<ssid>", "network SSID");
    wifi_connect_args.password = arg_str0(NULL, NULL, "[password]",
                                          "network password (omit for open)");
    wifi_connect_args.timeout = arg_int0(NULL, "timeout", "<seconds>",
                                         "join timeout (default 20)");
    wifi_connect_args.end = arg_end(3);

    wifi_add_args.ssid = arg_str1(NULL, NULL, "<ssid>", "network SSID");
    wifi_add_args.password = arg_str0(NULL, NULL, "[password]",
                                      "network password (omit for open)");
    wifi_add_args.end = arg_end(2);

    wifi_idx_args.idx = arg_int1(NULL, NULL, "<n>", "profile index (wifi-list)");
    wifi_idx_args.end = arg_end(1);
#endif /* CONFIG_FEA_TRANSPORT_WIFI */
}

esp_err_t node_console_start(void)
{
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = CONSOLE_PROMPT;
    repl_config.task_stack_size = 6144;
    repl_config.task_priority = 2;
    repl_config.max_cmdline_length = 256;

    /* esp_console_new_repl_stdio() does the whole console bring-up in one
     * call: esp_console_init(), the built-in `help` command registration
     * and the linenoise wiring — so do NOT call esp_console_init() /
     * esp_console_register_help_command() separately (the second init would
     * fail with ESP_ERR_INVALID_STATE).  Custom commands are registered
     * after the REPL object exists but before it is started. */
    esp_console_repl_t *repl = NULL;
    esp_err_t ret = esp_console_new_repl_stdio(&repl_config, &repl);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "console REPL creation failed: %s", esp_err_to_name(ret));
        return ret;
    }

    register_console_commands();

    ret = esp_console_start_repl(repl);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "console REPL start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "UART console up (type 'help')");
    printf("\n"
           "espbrew-node console — type 'help' for the command list.\n"
           "TAB completes, arrow keys walk history.\n\n");
    return ESP_OK;
}