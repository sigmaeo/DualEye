#include "dualeye_power.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"

enum {
    BOOT_BUTTON = GPIO_NUM_0,
    DEBOUNCE_US = 30000,
    PAIR_HOLD_US = 1500000,
    STANDBY_HOLD_US = 5000000,
    RELEASE_WAIT_US = 1000000,
};

static bool raw_pressed, armed, pair_sent, standby;
static int64_t changed_at, pressed_at, released_at;
static const char *TAG = "dualeye_power";

void dualeye_power_init(void)
{
    gpio_deep_sleep_hold_dis();
    ESP_ERROR_CHECK(rtc_gpio_deinit(BOOT_BUTTON));
    const gpio_config_t button = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));
    if (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT1)) {
        ESP_LOGI(TAG, "Woke from standby via BOOT");
    }
}

static dualeye_power_action_t hold_action(int64_t duration)
{
    if (duration >= STANDBY_HOLD_US) {
        standby = true;
        return DUALEYE_POWER_BLANK;
    }
    if (!pair_sent && duration >= PAIR_HOLD_US) {
        pair_sent = true;
        return DUALEYE_POWER_PAIR;
    }
    return DUALEYE_POWER_NONE;
}

dualeye_power_action_t dualeye_power_poll(void)
{
    const int64_t now = esp_timer_get_time();
    const bool pressed = gpio_get_level(BOOT_BUTTON) == 0;
    if (pressed != raw_pressed) {
        raw_pressed = pressed;
        changed_at = now;
        if (standby && pressed) {
            released_at = 0;
        }
    }
    if (now - changed_at < DEBOUNCE_US) {
        return DUALEYE_POWER_NONE;
    }

    if (standby) {
        if (pressed) {
            return DUALEYE_POWER_NONE;
        }
        if (!released_at) {
            released_at = now;
            ESP_LOGI(TAG, "BOOT released. Waiting one second");
        } else if (now - released_at >= RELEASE_WAIT_US) {
            return DUALEYE_POWER_SLEEP;
        }
        return DUALEYE_POWER_NONE;
    }
    if (!pressed) {
        const dualeye_power_action_t action = pressed_at
            ? hold_action(changed_at - pressed_at) : DUALEYE_POWER_NONE;
        armed = true; // Ignore the press that may still be held at wake-up.
        pressed_at = 0;
        pair_sent = false;
        return action;
    }
    if (!armed) {
        return DUALEYE_POWER_NONE;
    }
    if (!pressed_at) {
        pressed_at = changed_at;
    }
    return hold_action(now - pressed_at);
}

void dualeye_power_sleep(void)
{
    ESP_ERROR_CHECK(rtc_gpio_init(BOOT_BUTTON));
    ESP_ERROR_CHECK(rtc_gpio_set_direction(BOOT_BUTTON, RTC_GPIO_MODE_INPUT_ONLY));
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(BOOT_BUTTON));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(BOOT_BUTTON));
    ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup_io(1ULL << BOOT_BUTTON, ESP_EXT1_WAKEUP_ANY_LOW));
    gpio_deep_sleep_hold_en();
    ESP_LOGI(TAG, "Entering deep sleep");
    esp_deep_sleep_start();
}
