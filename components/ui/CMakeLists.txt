# 将工程根目录 ui/ 下的平台无关 LVGL 源码包装成 ESP-IDF 组件，
# 桌面仿真仍直接 glob 同一批 ui/*.c。
set(UI_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ui")

file(GLOB_RECURSE UI_SOURCES "${UI_DIR}/*.c")

idf_component_register(
    SRCS ${UI_SOURCES}
    INCLUDE_DIRS
        "${UI_DIR}"
        "${UI_DIR}/assets"
        "${UI_DIR}/assets/icons"
        "${UI_DIR}/widgets"
        "${UI_DIR}/screens"
    REQUIRES lvgl
)
