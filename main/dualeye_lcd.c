#include "dualeye_lcd.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "dualeye_lcd";

// Waveshare 32267, intact board, using the reference driver's 90° orientation.
static const struct {
    int cs;
    int reset;
    int backlight;
    bool mirror;
} connections[LCD_COUNT] = {
    { .cs = 47, .reset = 48, .backlight = 46, .mirror = false },
    { .cs = 38, .reset = 8,  .backlight = 39, .mirror = true },
};

static esp_lcd_panel_handle_t panels[LCD_COUNT];
static SemaphoreHandle_t transfer_done;
static bool transfer_pending;

static bool color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event,
                       void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(context, &wake);
    return wake == pdTRUE;
}

void dualeye_lcd_init(void)
{
    transfer_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(transfer_done ? ESP_OK : ESP_ERR_NO_MEM);

    const spi_bus_config_t bus = {
        .sclk_io_num = 41,
        .mosi_io_num = 42,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_SIZE * LCD_STRIPE_ROWS * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

    const ledc_timer_config_t pwm = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&pwm));

    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        const ledc_channel_config_t light = {
            .gpio_num = connections[eye].backlight,
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = eye,
            .timer_sel = LEDC_TIMER_0,
            .duty = 0,
        };
        ESP_ERROR_CHECK(ledc_channel_config(&light));

        const esp_lcd_panel_io_spi_config_t io_config = {
            .cs_gpio_num = connections[eye].cs,
            .dc_gpio_num = 45,
            .spi_mode = 0,
            .pclk_hz = 80 * 1000 * 1000,
            .trans_queue_depth = 1,
            .on_color_trans_done = color_done,
            .user_ctx = transfer_done,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
        };
        esp_lcd_panel_io_handle_t io;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &io));

        const esp_lcd_panel_dev_config_t panel_config = {
            .reset_gpio_num = connections[eye].reset,
            .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
            .bits_per_pixel = 16,
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(io, &panel_config, &panels[eye]));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panels[eye]));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panels[eye]));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panels[eye], true));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panels[eye], true));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panels[eye], connections[eye].mirror,
                                            connections[eye].mirror));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panels[eye], true));
        ESP_LOGI(TAG, "LCD%u initialized (CS GPIO%d)", eye + 1, connections[eye].cs);
    }
}

void dualeye_lcd_enable_backlights(void)
{
    const uint32_t duty_70_percent = (1u << LEDC_TIMER_10_BIT) * 70 / 100;
    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, eye, duty_70_percent));
        ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, eye));
    }
}

void dualeye_lcd_draw(unsigned eye, int row, const uint16_t *pixels)
{
    dualeye_lcd_wait();
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panels[eye], 0, row, LCD_SIZE,
                                             row + LCD_STRIPE_ROWS, pixels));
    transfer_pending = true;
}

void dualeye_lcd_wait(void)
{
    if (transfer_pending) {
        ESP_ERROR_CHECK(xSemaphoreTake(transfer_done, pdMS_TO_TICKS(100)) == pdTRUE
                        ? ESP_OK : ESP_ERR_TIMEOUT);
        transfer_pending = false;
    }
}
