#pragma once

#include "workshop_profile.h"

void blink_audio_init(void);
void blink_audio_sleep(void);
void blink_audio_play(void);
void blink_audio_configure(const workshop_profile_t *profile);
