#include "blink_audio.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

enum {
    SAMPLE_RATE = WORKSHOP_AUDIO_RATE,
    FRAMES_PER_BLOCK = 128,
    SPEAKER_VOLUME = 60,
    AMPLIFIER_ENABLE = GPIO_NUM_9,
};

static const char *TAG = "blink_audio";
static i2s_chan_handle_t tx_channel;
static TaskHandle_t audio_task;
static SemaphoreHandle_t sound_lock;
static esp_codec_dev_handle_t output;
static const int16_t *default_samples;
static size_t default_count;
static const uint8_t *samples;
static size_t sample_count;
static bool enabled = true;
static bool playing;
static unsigned volume = SPEAKER_VOLUME;
static unsigned pause_ms;
static unsigned revision;
static int64_t blocked_until;

#ifdef DUALEYE_LOCAL_BLINK_PCM
extern const int16_t local_pcm[] asm("_binary_blink_pcm_start");
extern const uint8_t local_pcm_end[] asm("_binary_blink_pcm_end");
#else
static int16_t builtin_pcm[SAMPLE_RATE * 90 / 1000];
#endif

static esp_err_t prepare_sound(void)
{
#ifdef DUALEYE_LOCAL_BLINK_PCM
    const size_t bytes = (uintptr_t)local_pcm_end - (uintptr_t)local_pcm;
    if (bytes == 0 || bytes % sizeof(int16_t) != 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    default_samples = local_pcm;
    default_count = bytes / sizeof(int16_t);
    ESP_LOGI(TAG, "Local blink sound loaded (%u samples)", (unsigned)default_count);
#else
    // A short, original descending chirp with a soft attack and decay.
    default_count = sizeof(builtin_pcm) / sizeof(*builtin_pcm);
    for (size_t i = 0; i < default_count; ++i) {
        const float t = (float)i / SAMPLE_RATE;
        const float envelope = fminf(1, t / 0.006f) * (1 - (float)i / default_count);
        const float phase = 6.2831853f * t * (1800 - 7200 * t);
        builtin_pcm[i] = (int16_t)(16000 * envelope * envelope * sinf(phase));
    }
    default_samples = builtin_pcm;
    ESP_LOGI(TAG, "Built-in blink sound loaded");
#endif
    samples = (const uint8_t *)default_samples;
    sample_count = default_count;
    return ESP_OK;
}

static void play_blinks(void *context)
{
    int16_t stereo[FRAMES_PER_BLOCK * 2];
    bool reported = false;
    unsigned speaker_volume = SPEAKER_VOLUME;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(sound_lock, portMAX_DELAY);
        if (!enabled || !volume) {
            xSemaphoreGive(sound_lock);
            continue;
        }
        const unsigned version = revision;
        const unsigned requested_volume = volume;
        playing = true;
        xSemaphoreGive(sound_lock);
        if (speaker_volume != requested_volume &&
            esp_codec_dev_set_out_vol(output, requested_volume) == ESP_CODEC_DEV_OK) {
            speaker_volume = requested_volume;
        }
        for (size_t offset = 0;;) {
            xSemaphoreTake(sound_lock, portMAX_DELAY);
            if (version != revision || offset >= sample_count) {
                xSemaphoreGive(sound_lock);
                break;
            }
            if (!pause_ms && ulTaskNotifyTake(pdTRUE, 0) != 0) {
                offset = 0; // A new blink replaces the previous sound.
            }
            for (size_t i = 0; i < FRAMES_PER_BLOCK; ++i) {
                int16_t mono = 0;
                if (offset < sample_count) {
                    memcpy(&mono, samples + offset * sizeof(mono), sizeof(mono));
                    ++offset;
                }
                stereo[2 * i] = mono;
                stereo[2 * i + 1] = mono;
            }
            const bool last_block = offset == sample_count;
            xSemaphoreGive(sound_lock);
            size_t bytes_written = 0;
            const esp_err_t err = i2s_channel_write(tx_channel, stereo, sizeof(stereo),
                                                     &bytes_written, 100);
            if (err != ESP_OK || bytes_written != sizeof(stereo)) {
                ESP_LOGW(TAG, "Blink playback interrupted (%s, %u bytes)",
                         esp_err_to_name(err), (unsigned)bytes_written);
                break;
            }
            if (!reported && last_block) {
                ESP_LOGI(TAG, "First blink sound sent to I2S");
                reported = true;
            }
        }
        xSemaphoreTake(sound_lock, portMAX_DELAY);
        playing = false;
        if (version == revision) {
            blocked_until = esp_timer_get_time() + (int64_t)pause_ms * 1000;
        }
        xSemaphoreGive(sound_lock);
    }
}

static esp_err_t start_audio(void)
{
    esp_err_t ret;
    i2c_master_bus_handle_t bus = NULL;
    const audio_codec_ctrl_if_t *control = NULL;
    const audio_codec_data_if_t *data = NULL;
    const audio_codec_gpio_if_t *gpio = NULL;
    const audio_codec_if_t *codec = NULL;
    esp_codec_dev_handle_t speaker = NULL;
    bool tx_enabled = false;

    ESP_RETURN_ON_ERROR(prepare_sound(), TAG, "Invalid local blink PCM");

    // Waveshare 32267. GPIO16 is ESP32-S3 TX to the codec's DSDIN.
    const i2c_master_bus_config_t i2c_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_11,
        .scl_io_num = GPIO_NUM_10,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_GOTO_ON_ERROR(i2c_new_master_bus(&i2c_config, &bus), fail, TAG, "I2C setup failed");
    ESP_GOTO_ON_ERROR(i2c_master_probe(bus, ES8311_CODEC_DEFAULT_ADDR >> 1, 100),
                      fail, TAG, "ES8311 did not respond");

    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = 3;
    channel_config.dma_frame_num = FRAMES_PER_BLOCK;
    channel_config.auto_clear_after_cb = true;
    ESP_GOTO_ON_ERROR(i2s_new_channel(&channel_config, &tx_channel, NULL),
                      fail, TAG, "I2S TX allocation failed");
    const i2s_std_config_t i2s_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                         I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = GPIO_NUM_12,
            .bclk = GPIO_NUM_13,
            .ws = GPIO_NUM_14,
            .dout = GPIO_NUM_16,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_GOTO_ON_ERROR(i2s_channel_init_std_mode(tx_channel, &i2s_config),
                      fail, TAG, "I2S setup failed");
    ESP_GOTO_ON_ERROR(i2s_channel_enable(tx_channel), fail, TAG, "I2S start failed");
    tx_enabled = true;

    audio_codec_i2c_cfg_t control_config = {
        .port = I2C_NUM_0,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = bus,
    };
    audio_codec_i2s_cfg_t data_config = {
        .port = I2S_NUM_0,
        .tx_handle = tx_channel,
    };
    control = audio_codec_new_i2c_ctrl(&control_config);
    data = audio_codec_new_i2s_data(&data_config);
    gpio = audio_codec_new_gpio();
    ESP_GOTO_ON_FALSE(control && data && gpio, ESP_FAIL, fail, TAG, "Codec interface setup failed");

    es8311_codec_cfg_t codec_config = {
        .ctrl_if = control,
        .gpio_if = gpio,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = AMPLIFIER_ENABLE,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
    };
    codec = es8311_codec_new(&codec_config);
    ESP_GOTO_ON_FALSE(codec, ESP_FAIL, fail, TAG, "ES8311 setup failed");
    esp_codec_dev_cfg_t speaker_config = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec,
        .data_if = data,
    };
    speaker = esp_codec_dev_new(&speaker_config);
    ESP_GOTO_ON_FALSE(speaker, ESP_FAIL, fail, TAG, "Speaker setup failed");
    esp_codec_dev_sample_info_t format = {
        .sample_rate = SAMPLE_RATE,
        .bits_per_sample = 16,
        .channel = 2,
    };
    ESP_GOTO_ON_FALSE(esp_codec_dev_open(speaker, &format) == ESP_CODEC_DEV_OK,
                      ESP_FAIL, fail, TAG, "Could not open ES8311 output");
    ESP_GOTO_ON_FALSE(esp_codec_dev_set_out_vol(speaker, SPEAKER_VOLUME) == ESP_CODEC_DEV_OK,
                      ESP_FAIL, fail, TAG, "Could not set speaker volume");
    sound_lock = xSemaphoreCreateMutex();
    ESP_GOTO_ON_FALSE(sound_lock, ESP_ERR_NO_MEM, fail, TAG, "Could not allocate sound lock");
    output = speaker;
    ESP_GOTO_ON_FALSE(xTaskCreatePinnedToCore(play_blinks, "blink_audio", 3072, NULL,
                                             5, &audio_task, 1) == pdPASS,
                      ESP_ERR_NO_MEM, fail, TAG, "Could not start blink audio task");
    ESP_LOGI(TAG, "ES8311 speaker ready at %d Hz", SAMPLE_RATE);
    return ESP_OK;

fail:
    if (sound_lock) {
        vSemaphoreDelete(sound_lock);
        sound_lock = NULL;
    }
    if (speaker) {
        esp_codec_dev_delete(speaker);
    }
    if (codec) {
        audio_codec_delete_codec_if(codec);
    }
    if (data) {
        audio_codec_delete_data_if(data);
    }
    if (gpio) {
        audio_codec_delete_gpio_if(gpio);
    }
    if (control) {
        audio_codec_delete_ctrl_if(control);
    }
    if (tx_enabled) {
        i2s_channel_disable(tx_channel);
    }
    if (tx_channel) {
        i2s_del_channel(tx_channel);
    }
    if (bus) {
        i2c_del_master_bus(bus);
    }
    return ret;
}

void blink_audio_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(AMPLIFIER_ENABLE, 0));
    ESP_ERROR_CHECK(gpio_set_direction(AMPLIFIER_ENABLE, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_hold_dis(AMPLIFIER_ENABLE));
    const esp_err_t err = start_audio();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Continuing without speaker audio: %s", esp_err_to_name(err));
    }
}

void blink_audio_sleep(void)
{
    if (audio_task) {
        xSemaphoreTake(sound_lock, portMAX_DELAY);
        enabled = false;
        ++revision;
        while (playing) {
            xSemaphoreGive(sound_lock);
            vTaskDelay(1);
            xSemaphoreTake(sound_lock, portMAX_DELAY);
        }
        xSemaphoreGive(sound_lock);
        if (esp_codec_dev_close(output) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "Could not put ES8311 to sleep");
        }
    }
    ESP_ERROR_CHECK(gpio_set_level(AMPLIFIER_ENABLE, 0));
    ESP_ERROR_CHECK(gpio_hold_en(AMPLIFIER_ENABLE));
}

void blink_audio_play(void)
{
    if (!audio_task) {
        return;
    }
    xSemaphoreTake(sound_lock, portMAX_DELAY);
    if (enabled && volume && (!pause_ms || (!playing && esp_timer_get_time() >= blocked_until))) {
        xTaskNotifyGive(audio_task);
    }
    xSemaphoreGive(sound_lock);
}

void blink_audio_configure(const workshop_profile_t *profile)
{
    if (!audio_task) {
        return;
    }
    xSemaphoreTake(sound_lock, portMAX_DELAY);
    samples = profile->audio.size ? profile->audio.data : (const uint8_t *)default_samples;
    sample_count = profile->audio.size ? profile->audio.size / sizeof(int16_t) : default_count;
    enabled = profile->sound_on;
    volume = profile->volume;
    pause_ms = profile->pause_ms;
    blocked_until = 0;
    ++revision;
    xTaskNotifyStateClear(audio_task);
    ulTaskNotifyValueClear(audio_task, UINT32_MAX);
    xSemaphoreGive(sound_lock);
}
