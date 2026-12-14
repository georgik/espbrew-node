# espbrew-node — ESP32-S31 coreboard (Gigabit Ethernet, RGMII).
#
# Each board folder is a complete ESP-IDF project; the shared components live
# in the repo-root components/ directory and are referenced through
# EXTRA_COMPONENT_DIRS.  Build with:
#
#     idf.py -C boards/s31-coreboard build
#
# (or tools/build.sh s31-coreboard).  CONFIG_IDF_TARGET is pinned in
# sdkconfig.defaults, so no `idf.py set-target` step is needed.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espbrew_node_s31_coreboard)