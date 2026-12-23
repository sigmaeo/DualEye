#include "workshop_profile.h"

#include <string.h>

#include "blink_audio.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "m4_eyes.h"
#include "nvs.h"
#include "nvs_flash.h"

enum { HEADER_SIZE = 72, SECTOR_SIZE = 4096 };
static const char *TAG = "workshop_store";
static const esp_partition_t *slots[2];
static nvs_handle_t settings;
static uint8_t active_slot = 0xff;
static esp_partition_mmap_handle_t active_map;
static size_t incoming_size;

static uint32_t le(const uint8_t *bytes, unsigned count)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= (uint32_t)bytes[i] << (8 * i);
    }
    return value;
}

static esp_err_t read_profile(const uint8_t *data, size_t size, workshop_profile_t *profile)
{
    if (size < HEADER_SIZE || memcmp(data, "CWP1", 4) || le(data + 4, 4) != size ||
        esp_rom_crc32_le(0, data + 12, size - 12) != le(data + 8, 4)) {
        return ESP_ERR_INVALID_CRC;
    }
    profile->eye_radius = le(data + 12, 2);
    profile->iris_radius = le(data + 14, 2);
    memcpy(profile->pupil[0], data + 16, 3);
    memcpy(profile->background[0], data + 19, 3);
    memcpy(profile->pupil[1], data + 22, 3);
    memcpy(profile->background[1], data + 25, 3);
    profile->sound_on = data[28] != 0;
    profile->volume = data[29];
    profile->pause_ms = le(data + 32, 4);
    if (profile->eye_radius < 100 || profile->eye_radius > 150 ||
        profile->iris_radius < 1 || profile->iris_radius >= profile->eye_radius ||
        data[28] > 1 || profile->volume > 100 || profile->pause_ms > WORKSHOP_PAUSE_MAX_MS) {
        return ESP_ERR_INVALID_ARG;
    }

    workshop_file_t files[9];
    size_t cursor = HEADER_SIZE;
    for (unsigned i = 0; i < 9; ++i) {
        const uint32_t length = le(data + 36 + i * 4, 4);
        if (length > size - cursor) {
            return ESP_ERR_INVALID_SIZE;
        }
        files[i] = (workshop_file_t){data + cursor, length};
        cursor += length;
    }
    if (cursor != size || !files[0].size || !files[1].size ||
        files[8].size > WORKSHOP_AUDIO_MAX || files[8].size % sizeof(int16_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    profile->iris[0] = files[4].size ? files[4] : files[0];
    profile->sclera[0] = files[5].size ? files[5] : files[1];
    profile->iris[1] = files[6].size ? files[6] : files[0];
    profile->sclera[1] = files[7].size ? files[7] : files[1];
    profile->upper = files[2];
    profile->lower = files[3];
    profile->audio = files[8];
    return ESP_OK;
}

static esp_err_t activate(uint8_t slot, size_t size, bool persist)
{
    const void *data;
    workshop_profile_t profile;
    esp_partition_mmap_handle_t map;
    esp_err_t err = esp_partition_mmap(slots[slot], 0, size, ESP_PARTITION_MMAP_DATA, &data, &map);
    if (err != ESP_OK) {
        return err;
    }
    err = read_profile(data, size, &profile);
    if (err == ESP_OK) {
        err = m4_eyes_prepare(&profile);
    }
    if (err == ESP_OK && persist) {
        err = nvs_set_u8(settings, "active", slot);
        if (err == ESP_OK) {
            err = nvs_commit(settings);
        }
    }
    if (err != ESP_OK) {
        m4_eyes_discard();
        esp_partition_munmap(map);
        return err;
    }

    m4_eyes_apply();
    blink_audio_configure(&profile);
    if (active_slot < 2) {
        esp_partition_munmap(active_map);
    }
    active_slot = slot;
    active_map = map;
    ESP_LOGI(TAG, "Workshop profile %c active (%u bytes)", 'A' + slot, (unsigned)size);
    return ESP_OK;
}

esp_err_t workshop_store_init(void)
{
    slots[0] = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "profile_a");
    slots[1] = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "profile_b");
    if (!slots[0] || !slots[1] || slots[0]->size < WORKSHOP_MAX_BYTES ||
        slots[1]->size < WORKSHOP_MAX_BYTES) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_open("workshop", NVS_READWRITE, &settings);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t slot;
    if (nvs_get_u8(settings, "active", &slot) == ESP_OK && slot < 2) {
        uint8_t header[8];
        err = esp_partition_read(slots[slot], 0, header, sizeof(header));
        if (err == ESP_OK) {
            const size_t size = le(header + 4, 4);
            err = size >= HEADER_SIZE && size <= WORKSHOP_MAX_BYTES ?
                  activate(slot, size, false) : ESP_ERR_INVALID_SIZE;
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Using Hazel after invalid stored profile: %s", esp_err_to_name(err));
        }
    }
    return ESP_OK;
}

static uint8_t staging_slot(void)
{
    return active_slot == 0 ? 1 : 0;
}

esp_err_t workshop_store_begin(size_t size)
{
    incoming_size = 0;
    if (size < HEADER_SIZE || size > WORKSHOP_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    const size_t erase_size = (size + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
    const esp_err_t err = esp_partition_erase_range(slots[staging_slot()], 0, erase_size);
    if (err == ESP_OK) {
        incoming_size = size;
    }
    return err;
}

esp_err_t workshop_store_write(size_t offset, const uint8_t *data, size_t size)
{
    if (offset > incoming_size || size > incoming_size - offset) {
        return ESP_ERR_INVALID_SIZE;
    }
    return esp_partition_write(slots[staging_slot()], offset, data, size);
}

esp_err_t workshop_store_commit(void)
{
    const size_t size = incoming_size;
    incoming_size = 0;
    return activate(staging_slot(), size, true);
}
