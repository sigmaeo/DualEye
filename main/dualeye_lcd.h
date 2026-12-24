#pragma once

#include <stdint.h>

enum {
    LCD_SIZE = 240,
    LCD_COUNT = 2,
    LCD_STRIPE_ROWS = 24,
};

void dualeye_lcd_init(void);
void dualeye_lcd_enable_backlights(void);
void dualeye_lcd_pairing_dot(int row, uint16_t *pixels);
void dualeye_lcd_sleep(void);

// Pixels are RGB565 in SPI byte order. The caller keeps the DMA buffer valid
// until dualeye_lcd_wait() returns.
void dualeye_lcd_draw(unsigned eye, int row, const uint16_t *pixels);
void dualeye_lcd_wait(void);
