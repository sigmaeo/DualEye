#pragma once

#include <stdint.h>

void m4_eyes_init(void);
void m4_eyes_update(int64_t now);
void m4_eyes_render(unsigned eye, int first_row, uint16_t *pixels);
