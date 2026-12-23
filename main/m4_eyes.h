#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "workshop_profile.h"

void m4_eyes_init(void);
esp_err_t m4_eyes_prepare(const workshop_profile_t *profile);
void m4_eyes_apply(void);
void m4_eyes_discard(void);
bool m4_eyes_update(int64_t now);
void m4_eyes_render(unsigned eye, int first_row, uint16_t *pixels);
