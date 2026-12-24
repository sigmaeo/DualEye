#pragma once

typedef enum {
    DUALEYE_POWER_NONE,
    DUALEYE_POWER_PAIR,
    DUALEYE_POWER_BLANK,
    DUALEYE_POWER_SLEEP,
} dualeye_power_action_t;

void dualeye_power_init(void);
dualeye_power_action_t dualeye_power_poll(void);
void dualeye_power_sleep(void);
