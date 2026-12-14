# Shared cluster-API component.
#
# esp_wifi + network_provisioning are required UNCONDITIONALLY: ESP-IDF computes
# component requirements in a separate `cmake -P` pass where board-level CMake
# variables and Kconfig values are not visible, so a conditional REQUIRES list
# silently drops them.  On boards without a Wi-Fi radio (ESP32-P4, e.g. M5Stack
# Unit PoE-P4) this is harmless: esp_wifi registers netif bindings + headers
# only, network_provisioning compiles without the SoftAP/BLE schemes (both
# CONFIG-gated), and ALL Wi-Fi code in flasher_net.c is compiled out behind
# CONFIG_FEA_TRANSPORT_WIFI — the unreferenced provisioning symbols are dropped
# by the linker's garbage collection.
idf_component_register(
    SRCS "main/flasher_net.c" "main/framebuffer.c" "main/device_identity.c"
         "main/system_update.c"
    INCLUDE_DIRS "main"
    REQUIRES "esp_eth" "esp_wifi" "esp_http_server" "esp_netif" "log"
             "esp_hw_support" "esp_psram" "network_provisioning" "nvs_flash"
             "led_state" "app_update" "esp_app_format"
             "esp-serial-flasher" "usb" "usb_host_cdc_acm"
    PRIV_REQUIRES "camera_server"
)