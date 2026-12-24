set(local_blink_pcm "${PROJECT_DIR}/_geheim/blink.pcm")
set(embedded_files "assets/hazel/iris.bmp" "assets/hazel/sclera.bmp"
                   "assets/hazel/upper.bmp" "assets/hazel/lower.bmp")
if(EXISTS "${local_blink_pcm}")
    list(APPEND embedded_files "${local_blink_pcm}")
endif()

idf_component_register(
    SRCS "main.c" "dualeye_lcd.c" "m4_eyes.c" "blink_audio.c"
         "workshop_profile.c" "workshop_ble.c" "dualeye_power.c"
    PRIV_REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_lcd
                  esp_lcd_gc9a01 esp_timer esp_hw_support esp_driver_i2c esp_driver_i2s
                  bt nvs_flash esp_partition
    EMBED_FILES ${embedded_files}
)

if(EXISTS "${local_blink_pcm}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DUALEYE_LOCAL_BLINK_PCM=1)
endif()
