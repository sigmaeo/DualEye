#pragma once

#include "esp_err.h"
#include "m4_eyes.h"

esp_err_t workshop_ble_init(void);
void workshop_ble_open_pairing(void);
bool workshop_ble_pairing_active(void);
void workshop_ble_shutdown(void);
void workshop_ble_update(m4_eyes_control_t *control);
