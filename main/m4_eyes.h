#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "dualeye_lcd.h"
#include "workshop_profile.h"

typedef enum {
    M4_EYES_AUTO,
    M4_EYES_LIVE_TOGETHER,
    M4_EYES_LIVE_SEPARATE,
} m4_eyes_mode_t;

enum {
    M4_EYES_GAZE_LIMIT = 1000,
    M4_EYES_BLINK_DEFAULT_MS = 55,
    M4_EYES_BLINK_MIN_MS = 40,
    M4_EYES_BLINK_MAX_MS = 500,
};

typedef struct {
    int16_t x, y;
} m4_eyes_position_t;

typedef struct {
    m4_eyes_mode_t mode;
    m4_eyes_position_t position[LCD_COUNT];
    uint16_t blink_close_ms[LCD_COUNT]; // Zero means no new blink was requested.
    bool mode_changed;
} m4_eyes_control_t;

void m4_eyes_init(void);
workshop_profile_t m4_eyes_builtin_profile(void);
esp_err_t m4_eyes_prepare(const workshop_profile_t *profile);
void m4_eyes_apply(void);
void m4_eyes_discard(void);
bool m4_eyes_update(int64_t now, const m4_eyes_control_t *control);
void m4_eyes_render(unsigned eye, int first_row, uint16_t *pixels);
