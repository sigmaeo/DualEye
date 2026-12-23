# Modified for DualEye: use ESP-IDF's split GPIO component and set the
# version locally in place of ESP-BSP's package_manager integration.
idf_component_register(SRCS "esp_lcd_gc9a01.c"
                       INCLUDE_DIRS "include"
                       REQUIRES "esp_lcd"
                       PRIV_REQUIRES "esp_driver_gpio")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
                           ESP_LCD_GC9A01_VER_MAJOR=2
                           ESP_LCD_GC9A01_VER_MINOR=0
                           ESP_LCD_GC9A01_VER_PATCH=4)
