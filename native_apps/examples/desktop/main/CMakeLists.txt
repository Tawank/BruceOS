idf_component_register(
    SRCS "desktop.c" "windows.c" "panel.c" "tray.c" "menu.c" "apps.c"
    INCLUDE_DIRS "." "../../../include" "../../../../src")
include(${CMAKE_CURRENT_LIST_DIR}/../../../lvgl.cmake)
bruce_use_lvgl(${COMPONENT_LIB})
