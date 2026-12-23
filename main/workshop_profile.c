#include "workshop_profile.h"

#include <stdlib.h>
#include <string.h>

#include "blink_audio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "m4_eyes.h"
#include "miniz.h"
#include "nvs.h"
#include "nvs_flash.h"

enum {
    V1_HEADER_SIZE = 72, HEADER_SIZE = 76, PATCH_HEADER_SIZE = 12,
    FILE_COUNT = 9, AUDIO_FILE = 8, TUNING_PATCH = 8, SOUND_PATCH = 9,
    SECTOR_SIZE = 4096,
};
static const char *TAG = "workshop_store";
static const esp_partition_t *slots[2];
static nvs_handle_t settings;
static uint8_t active_slot = 0xff;
static esp_partition_mmap_handle_t active_map;
static const uint8_t *active_data;
static size_t active_size;
static size_t incoming_size;

static uint32_t le(const uint8_t *bytes, unsigned count)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= (uint32_t)bytes[i] << (8 * i);
    }
    return value;
}

static void put_le(uint8_t *bytes, uint32_t value, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        bytes[i] = value >> (8 * i);
    }
}

static bool read_parts(const uint8_t *data, size_t size, workshop_file_t files[FILE_COUNT])
{
    const size_t header_size = data[3] == '1' ? V1_HEADER_SIZE : HEADER_SIZE;
    if (size < header_size ||
        (memcmp(data, "CWP1", 4) && memcmp(data, "CWP2", 4)) || le(data + 4, 4) != size ||
        esp_rom_crc32_le(0, data + 12, size - 12) != le(data + 8, 4)) {
        return false;
    }
    size_t cursor = header_size;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        const uint32_t length = le(data + 36 + i * 4, 4);
        if (length > size - cursor) {
            return false;
        }
        files[i] = (workshop_file_t){data + cursor, length};
        cursor += length;
    }
    return cursor == size && files[0].size && files[1].size &&
           files[AUDIO_FILE].size <= WORKSHOP_AUDIO_MAX &&
           files[AUDIO_FILE].size % sizeof(int16_t) == 0;
}

static esp_err_t read_profile(const uint8_t *data, size_t size, workshop_profile_t *profile)
{
    workshop_file_t files[FILE_COUNT];
    if (size < V1_HEADER_SIZE || !read_parts(data, size, files)) {
        return ESP_ERR_INVALID_CRC;
    }
    *profile = (workshop_profile_t){0};
    profile->eye_radius = le(data + 12, 2);
    profile->iris_radius = le(data + 14, 2);
    memcpy(profile->pupil[0], data + 16, 3);
    memcpy(profile->background[0], data + 19, 3);
    memcpy(profile->pupil[1], data + 22, 3);
    memcpy(profile->background[1], data + 25, 3);
    if (data[3] == '2') {
        memcpy(profile->eyelid_color, data + 72, 3);
    }
    profile->sound_on = data[28] != 0;
    profile->volume = data[29];
    profile->pause_ms = le(data + 32, 4);
    if (profile->eye_radius < 100 || profile->eye_radius > 150 ||
        profile->iris_radius < 1 || profile->iris_radius >= profile->eye_radius ||
        data[28] > 1 || profile->volume > 100 || profile->pause_ms > WORKSHOP_PAUSE_MAX_MS) {
        return ESP_ERR_INVALID_ARG;
    }

    profile->iris[0] = files[4].size ? files[4] : files[0];
    profile->sclera[0] = files[5].size ? files[5] : files[1];
    profile->iris[1] = files[6].size ? files[6] : files[0];
    profile->sclera[1] = files[7].size ? files[7] : files[1];
    profile->upper = files[2];
    profile->lower = files[3];
    profile->audio = files[AUDIO_FILE];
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
    active_data = data;
    active_size = size;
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
            err = size >= V1_HEADER_SIZE && size <= WORKSHOP_MAX_BYTES ?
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

static esp_err_t erase_slot(uint8_t slot, size_t size)
{
    const size_t erase_size = (size + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
    return esp_partition_erase_range(slots[slot], 0, erase_size);
}

static esp_err_t write_bytes(uint8_t slot, size_t offset, const uint8_t *bytes, size_t size)
{
    // The flash driver disables cache during writes. Stage mapped and PSRAM data in internal RAM.
    uint8_t block[512];
    for (size_t cursor = 0; cursor < size;) {
        const size_t remaining = size - cursor;
        const size_t length = remaining < sizeof(block) ? remaining : sizeof(block);
        memcpy(block, bytes + cursor, length);
        const esp_err_t err = esp_partition_write(slots[slot], offset + cursor, block, length);
        if (err != ESP_OK) {
            return err;
        }
        cursor += length;
    }
    return ESP_OK;
}

esp_err_t workshop_store_begin(size_t size)
{
    incoming_size = 0;
    if (size < PATCH_HEADER_SIZE || size > WORKSHOP_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_err_t err = erase_slot(staging_slot(), size);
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

static void builtin_parts(uint8_t header[HEADER_SIZE], workshop_file_t files[FILE_COUNT])
{
    const workshop_profile_t profile = m4_eyes_builtin_profile();
    put_le(header + 12, profile.eye_radius, 2);
    put_le(header + 14, profile.iris_radius, 2);
    memcpy(header + 16, profile.pupil[0], 3);
    memcpy(header + 19, profile.background[0], 3);
    memcpy(header + 22, profile.pupil[1], 3);
    memcpy(header + 25, profile.background[1], 3);
    header[28] = profile.sound_on;
    header[29] = profile.volume;
    files[0] = profile.iris[0];
    files[1] = profile.sclera[0];
    files[2] = profile.upper;
    files[3] = profile.lower;
}

static esp_err_t apply_patch(uint8_t slot, const uint8_t *patch, size_t size)
{
    if (esp_rom_crc32_le(0, patch + 8, size - 8) != le(patch + 4, 4)) {
        return ESP_ERR_INVALID_CRC;
    }
    uint8_t header[HEADER_SIZE] = "CWP2";
    workshop_file_t files[FILE_COUNT] = {0};
    if (active_data) {
        if (!read_parts(active_data, active_size, files)) {
            return ESP_ERR_INVALID_CRC;
        }
        memcpy(header + 12, active_data + 12, 24);
        if (active_data[3] == '2') {
            memcpy(header + 72, active_data + 72, 3);
        }
    } else {
        builtin_parts(header, files);
    }

    const workshop_file_t body = {patch + PATCH_HEADER_SIZE, size - PATCH_HEADER_SIZE};
    const unsigned part = patch[8];
    if (part < AUDIO_FILE && (part >= 2 || body.size)) {
        files[part] = body;
    } else if (part == TUNING_PATCH && body.size == 19) {
        memcpy(header + 12, body.data, 16);
        memcpy(header + 72, body.data + 16, 3);
    } else if (part == SOUND_PATCH && body.size >= 8) {
        memcpy(header + 28, body.data, 8);
        files[AUDIO_FILE] = (workshop_file_t){body.data + 8, body.size - 8};
    } else {
        return ESP_ERR_INVALID_ARG;
    }

    size_t total = HEADER_SIZE;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        total += files[i].size;
        put_le(header + 36 + i * 4, files[i].size, 4);
    }
    if (total > WORKSHOP_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    put_le(header + 4, total, 4);
    uint32_t crc = esp_rom_crc32_le(0, header + 12, HEADER_SIZE - 12);
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (files[i].size) {
            crc = esp_rom_crc32_le(crc, files[i].data, files[i].size);
        }
    }
    put_le(header + 8, crc, 4);

    esp_err_t err = erase_slot(slot, total);
    if (err == ESP_OK) {
        err = esp_partition_write(slots[slot], 0, header, sizeof(header));
    }
    size_t offset = HEADER_SIZE;
    for (unsigned i = 0; err == ESP_OK && i < FILE_COUNT; ++i) {
        err = write_bytes(slot, offset, files[i].data, files[i].size);
        offset += files[i].size;
    }
    return err == ESP_OK ? activate(slot, total, true) : err;
}

static esp_err_t unpack(const uint8_t *packet, size_t size, uint8_t **bytes, size_t *length)
{
    *length = le(packet + 4, 4);
    if (*length < PATCH_HEADER_SIZE || *length > WORKSHOP_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    tinfl_decompressor *decoder = malloc(sizeof(*decoder));
    if (!decoder) {
        return ESP_ERR_NO_MEM;
    }
    *bytes = heap_caps_malloc(*length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!*bytes) {
        free(decoder);
        return ESP_ERR_NO_MEM;
    }
    tinfl_init(decoder);
    size_t input = size - 8;
    size_t output = *length;
    const tinfl_status result = tinfl_decompress(decoder, packet + 8, &input, *bytes, *bytes,
                                               &output, TINFL_FLAG_PARSE_ZLIB_HEADER |
                                               TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    free(decoder);
    return result == TINFL_STATUS_DONE && input == size - 8 && output == *length ?
           ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t workshop_store_commit(void)
{
    const size_t size = incoming_size;
    incoming_size = 0;
    const uint8_t slot = staging_slot();
    uint8_t magic[4];
    esp_err_t err = esp_partition_read(slots[slot], 0, magic, sizeof(magic));
    if (err != ESP_OK) {
        return err;
    }
    const bool packed = memcmp(magic, "CWZ1", 4) == 0;
    if (!packed && memcmp(magic, "CWD1", 4)) {
        return activate(slot, size, true);
    }
    const void *input;
    esp_partition_mmap_handle_t map;
    err = esp_partition_mmap(slots[slot], 0, size, ESP_PARTITION_MMAP_DATA, &input, &map);
    if (err != ESP_OK) {
        return err;
    }
    size_t length = size;
    uint8_t *bytes = NULL;
    if (packed) {
        err = unpack(input, size, &bytes, &length);
    } else {
        bytes = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (bytes) {
            memcpy(bytes, input, size);
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    esp_partition_munmap(map);
    if (err == ESP_OK && !memcmp(bytes, "CWD1", 4)) {
        err = apply_patch(slot, bytes, length);
    } else if (err == ESP_OK) {
        workshop_profile_t profile;
        err = read_profile(bytes, length, &profile);
        if (err == ESP_OK) {
            err = erase_slot(slot, length);
        }
        if (err == ESP_OK) {
            err = write_bytes(slot, 0, bytes, length);
        }
        if (err == ESP_OK) {
            err = activate(slot, length, true);
        }
    }
    heap_caps_free(bytes);
    return err;
}
