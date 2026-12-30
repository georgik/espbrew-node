# Interactive UART console component (see Kconfig.projbuild / node_console.h).
#
# esp_wifi is required UNCONDITIONALLY for the same reason flasher_net does
# it: component requirements are computed in a separate cmake pass where
# Kconfig values are not visible.  On boards without a Wi-Fi radio
# (CONFIG_FEA_TRANSPORT_WIFI=n) the Wi-Fi command sources compile to nothing
# and the unreferenced symbols are dropped by the linker.
idf_component_register(
    SRCS "node_console.c"
    INCLUDE_DIRS "include"
    REQUIRES "console" "nvs_flash" "flasher_net" "esp_wifi" "log"
)