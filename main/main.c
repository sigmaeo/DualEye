#include "blink_audio.h"
#include "dualeye_lcd.h"
#include "m4_eyes.h"
#include "workshop_ble.h"
#include "workshop_profile.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "dualeye";

void app_main(void)
{
    uint16_t *buffers[2];
    for (unsigned i = 0; i < 2; ++i) {
        buffers[i] = heap_caps_malloc(LCD_SIZE * LCD_STRIPE_ROWS * sizeof(uint16_t),
                                      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        ESP_ERROR_CHECK(buffers[i] ? ESP_OK : ESP_ERR_NO_MEM);
    }

    dualeye_lcd_init();
    m4_eyes_init();
    blink_audio_init();
    esp_err_t workshop = workshop_store_init();
    if (workshop == ESP_OK) {
        workshop = workshop_ble_init();
    }
    if (workshop != ESP_OK) {
        ESP_LOGW(TAG, "Bluetooth workshop unavailable: %s", esp_err_to_name(workshop));
    }

    unsigned buffer = 0;
    unsigned frames = 0;
    int64_t report_start = 0;
    m4_eyes_control_t control = {0};
    for (;;) {
        if (workshop == ESP_OK) {
            workshop_ble_update(&control);
        }
        if (m4_eyes_update(esp_timer_get_time(), &control)) {
            blink_audio_play();
        }
        for (int row = 0; row < LCD_SIZE; row += LCD_STRIPE_ROWS) {
            for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
                m4_eyes_render(eye, row, buffers[buffer]);
                dualeye_lcd_draw(eye, row, buffers[buffer]);
                buffer ^= 1;
            }
        }
        dualeye_lcd_wait();

        const int64_t now = esp_timer_get_time();
        if (report_start == 0) {
            dualeye_lcd_enable_backlights();
            ESP_LOGI(TAG, "M4_Eyes rendering on both displays");
            report_start = now;
        }
        ++frames;
        // A fast DMA transfer can finish before the renderer waits on it.
        // Give the idle task time even if none of those waits blocks.
        if (frames % 16 == 0) {
            vTaskDelay(1);
        }
        if (now - report_start >= 5000000) {
            ESP_LOGI(TAG, "Both displays: %.1f fps", frames * 1000000.0 / (now - report_start));
            report_start = now;
            frames = 0;
        }
    }
}
