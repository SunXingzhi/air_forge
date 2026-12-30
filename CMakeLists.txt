# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# LVGL 9.3 位于 third_party/lvgl（由 scripts/fetch_deps.py 拉取）；
# 根目录 lv_conf.h 通过全局 include 路径供 LVGL 使用。
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/third_party")
include_directories("${CMAKE_CURRENT_LIST_DIR}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(air_forge)