idf_component_register(
    SRCS "main.c" "dualeye_lcd.c" "m4_eyes.c"
    PRIV_REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_lcd
                  esp_lcd_gc9a01 esp_timer esp_hw_support
    EMBED_FILES "assets/hazel/iris.bmp" "assets/hazel/sclera.bmp"
                "assets/hazel/upper.bmp" "assets/hazel/lower.bmp"
)
