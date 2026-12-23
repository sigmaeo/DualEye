#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

enum {
    WORKSHOP_MAX_BYTES = 2 * 1024 * 1024,
    WORKSHOP_AUDIO_RATE = 16000,
    WORKSHOP_AUDIO_MAX = WORKSHOP_AUDIO_RATE * 10 * 2,
    WORKSHOP_PAUSE_MAX_MS = 600000,
};

typedef struct {
    const uint8_t *data;
    size_t size;
} workshop_file_t;

typedef struct {
    int eye_radius;
    int iris_radius;
    uint8_t pupil[2][3];
    uint8_t background[2][3];
    uint8_t eyelid_color[3];
    workshop_file_t iris[2];
    workshop_file_t sclera[2];
    workshop_file_t upper;
    workshop_file_t lower;
    workshop_file_t audio;
    bool sound_on;
    unsigned volume;
    unsigned pause_ms;
} workshop_profile_t;

esp_err_t workshop_store_init(void);
esp_err_t workshop_store_begin(size_t size);
esp_err_t workshop_store_write(size_t offset, const uint8_t *data, size_t size);
esp_err_t workshop_store_commit(void);
