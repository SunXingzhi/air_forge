idf_component_register(
    SRCS "src/controls.c"
    INCLUDE_DIRS "include"
    REQUIRES p169h002 esp_driver_gpio esp_timer
)
