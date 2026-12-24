#include "workshop_ble.h"

#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "host/ble_att.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "store/config/ble_store_config.h"
#include "workshop_profile.h"

void ble_store_config_init(void);

enum {
    WINDOW_MS = 120000,
    MAX_PACKET = 244,
    BOTH_EYES = (1 << LCD_COUNT) - 1,
};
// Transfer states occupy values 0–5 on the wire.
typedef enum {
    STATE_IDLE, STATE_PREPARING, STATE_RECEIVING, STATE_COMMITTING, STATE_SAVED, STATE_FAILED,
} transfer_state_t;
// Appended to the existing encrypted command characteristic without changing its status reply.
// 05 mode (0 auto, 1 together, 2 separate)
// 06 eye-mask x:i16le y:i16le, in -1000..1000 with positive axes right/down
// 07 eye-mask [close-ms:u16le], with optional duration (default 55 ms)
// 08 capability probe, acknowledged on firmware with live control
// 09 capability probe for CWP2 full profiles, CWD1 updates and CWZ1 compression
// Eye mask: 1 left, 2 right, 3 both. Together mode accepts only 3.
enum { PING, BEGIN, DATA, COMMIT, ABORT, LIVE_MODE, LIVE_GAZE, LIVE_BLINK, LIVE_PROBE, PROFILE_PROBE };

#define WORKSHOP_UUID(id) BLE_UUID128_INIT(0x10, 0x9a, 0x91, 0x20, 0xbc, 0x75, 0xe9, 0xb3, \
                                          0x44, 0x4b, 0xc3, 0xaf, id, 0x61, 0x09, 0x7d)
static const ble_uuid128_t service_uuid = WORKSHOP_UUID(1);
static const ble_uuid128_t status_uuid = WORKSHOP_UUID(2);
static const ble_uuid128_t command_uuid = WORKSHOP_UUID(3);
static const char *TAG = "workshop_ble";

static SemaphoreHandle_t transfer_lock;
static transfer_state_t state;
static size_t declared_size, received_size;
static bool work_claimed, abandoned;
static m4_eyes_control_t live_control;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint8_t address_type;
static int64_t window_end;
static atomic_bool pairing_active;
static atomic_bool stopping;
static struct ble_npl_event open_event;
static struct ble_npl_callout close_event;

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static unsigned read_u16(const uint8_t *bytes)
{
    return bytes[0] | (unsigned)bytes[1] << 8;
}

static int read_i16(const uint8_t *bytes)
{
    const unsigned value = read_u16(bytes);
    return value < 0x8000 ? (int)value : (int)value - 0x10000;
}

static void reset_transfer(void)
{
    if (work_claimed) {
        abandoned = true;
    } else {
        state = STATE_IDLE;
    }
}

static void set_live_mode(m4_eyes_mode_t mode)
{
    if (mode == live_control.mode) {
        return;
    }
    if (mode == M4_EYES_AUTO) {
        live_control = (m4_eyes_control_t){.mode_changed = true};
    } else {
        if (mode == M4_EYES_LIVE_TOGETHER) {
            const m4_eyes_position_t left = live_control.position[0];
            const m4_eyes_position_t right = live_control.position[1];
            live_control.position[0] = live_control.position[1] = (m4_eyes_position_t){
                (left.x + right.x) / 2, (left.y + right.y) / 2,
            };
        }
        live_control.mode = mode;
        live_control.mode_changed = true;
        for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
            live_control.blink_close_ms[eye] = 0;
        }
    }
    ESP_LOGI(TAG, "Eye control: %s", mode == M4_EYES_AUTO ? "automatic" :
             mode == M4_EYES_LIVE_TOGETHER ? "live together" : "live separate");
}

static bool live_eye_mask(unsigned mask)
{
    return mask && mask <= BOTH_EYES &&
           (live_control.mode == M4_EYES_LIVE_SEPARATE ||
            (live_control.mode == M4_EYES_LIVE_TOGETHER && mask == BOTH_EYES));
}

static bool command(const uint8_t *packet, size_t length)
{
    switch (packet[0]) {
    case PING:
        return length == 1;
    case BEGIN:
        if (length != 5 || work_claimed || state == STATE_PREPARING ||
            state == STATE_RECEIVING || state == STATE_COMMITTING) {
            return false;
        }
        declared_size = read_u32(packet + 1);
        received_size = 0;
        abandoned = false;
        state = STATE_PREPARING;
        return true;
    case DATA:
        if (length <= 5 || state != STATE_RECEIVING || read_u32(packet + 1) != received_size) {
            return false;
        }
        if (workshop_store_write(received_size, packet + 5, length - 5) != ESP_OK) {
            state = STATE_FAILED;
            return false;
        }
        received_size += length - 5;
        return true;
    case COMMIT:
        if (length != 1 || state != STATE_RECEIVING || received_size != declared_size) {
            return false;
        }
        state = STATE_COMMITTING;
        return true;
    case ABORT:
        if (length != 1) {
            return false;
        }
        reset_transfer();
        return true;
    case LIVE_MODE:
        if (length != 2 || packet[1] > M4_EYES_LIVE_SEPARATE) {
            return false;
        }
        set_live_mode(packet[1]);
        return true;
    case LIVE_GAZE: {
        if (length != 6 || !live_eye_mask(packet[1])) {
            return false;
        }
        const int x = read_i16(packet + 2);
        const int y = read_i16(packet + 4);
        if (x < -M4_EYES_GAZE_LIMIT || x > M4_EYES_GAZE_LIMIT ||
            y < -M4_EYES_GAZE_LIMIT || y > M4_EYES_GAZE_LIMIT) {
            return false;
        }
        for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
            if (packet[1] & (1u << eye)) {
                live_control.position[eye] = (m4_eyes_position_t){x, y};
            }
        }
        return true;
    }
    case LIVE_BLINK: {
        if ((length != 2 && length != 4) || !live_eye_mask(packet[1])) {
            return false;
        }
        const unsigned duration = length == 4 ? read_u16(packet + 2) : M4_EYES_BLINK_DEFAULT_MS;
        if (duration < M4_EYES_BLINK_MIN_MS || duration > M4_EYES_BLINK_MAX_MS) {
            return false;
        }
        for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
            if (packet[1] & (1u << eye)) {
                live_control.blink_close_ms[eye] = duration;
            }
        }
        return true;
    }
    case LIVE_PROBE:
    case PROFILE_PROBE:
        return length == 1;
    default:
        return false;
    }
}

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (atomic_load(&stopping) || conn != connection) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        const uint16_t payload = ble_att_mtu(conn) - 3;
        const uint16_t packet_size = payload > MAX_PACKET ? MAX_PACKET : payload;
        xSemaphoreTake(transfer_lock, portMAX_DELAY);
        const uint8_t info[] = {
            1, state, packet_size & 255, packet_size >> 8,
            WORKSHOP_MAX_BYTES & 255, (WORKSHOP_MAX_BYTES >> 8) & 255,
            (WORKSHOP_MAX_BYTES >> 16) & 255, WORKSHOP_MAX_BYTES >> 24,
        };
        xSemaphoreGive(transfer_lock);
        return os_mbuf_append(ctx->om, info, sizeof(info)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint8_t packet[MAX_PACKET];
    const uint16_t length = OS_MBUF_PKTLEN(ctx->om);
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || length == 0 || length > sizeof(packet) ||
        os_mbuf_copydata(ctx->om, 0, length, packet) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    xSemaphoreTake(transfer_lock, portMAX_DELAY);
    const bool accepted = command(packet, length);
    xSemaphoreGive(transfer_lock);
    return accepted ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_chr_def characteristics[] = {
    {.uuid = &status_uuid.u, .access_cb = gatt_access, .flags = BLE_GATT_CHR_F_READ},
    {.uuid = &command_uuid.u, .access_cb = gatt_access,
     .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC},
    {0},
};
static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u, .characteristics = characteristics},
    {0},
};

static int gap_event(struct ble_gap_event *event, void *arg);

static void advertise(void)
{
    if (atomic_load(&stopping) || !ble_hs_synced() ||
        connection != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active() ||
        esp_timer_get_time() >= window_end) {
        return;
    }
    const struct ble_hs_adv_fields advertisement = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
        .name = (const uint8_t *)"DualEye", .name_len = 7, .name_is_complete = 1,
    };
    const struct ble_gap_adv_params parameters = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    if (ble_gap_adv_set_fields(&advertisement) != 0 ||
        ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL) != 0) {
        ESP_LOGW(TAG, "Could not open Bluetooth discovery");
    }
}

static void finish_pairing_window(void)
{
    window_end = 0;
    atomic_store(&pairing_active, false);
    ble_npl_callout_stop(&close_event);
    if (ble_gap_adv_active()) {
        ble_gap_adv_stop();
    }
}

static void close_window(struct ble_npl_event *event)
{
    if (!window_end || atomic_load(&stopping)) {
        return;
    }
    const int64_t remaining_us = window_end - esp_timer_get_time();
    if (remaining_us > 0) {
        const ble_npl_time_t ticks = ble_npl_time_ms_to_ticks32((remaining_us + 999) / 1000);
        ble_npl_callout_reset(&close_event, ticks ? ticks : 1);
        return;
    }
    finish_pairing_window();
    if (connection != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }
    ESP_LOGI(TAG, "Bluetooth pairing window expired");
}

static void open_window(struct ble_npl_event *event)
{
    if (atomic_load(&stopping) || connection != BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    window_end = esp_timer_get_time() + (int64_t)WINDOW_MS * 1000;
    atomic_store(&pairing_active, true);
    ble_npl_callout_reset(&close_event, ble_npl_time_ms_to_ticks32(WINDOW_MS));
    advertise();
    ESP_LOGI(TAG, "DualEye discoverable for %d seconds", WINDOW_MS / 1000);
}

static void disconnect(void)
{
    connection = BLE_HS_CONN_HANDLE_NONE;
    xSemaphoreTake(transfer_lock, portMAX_DELAY);
    reset_transfer();
    set_live_mode(M4_EYES_AUTO);
    xSemaphoreGive(transfer_lock);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            advertise();
        } else if (atomic_load(&stopping) || esp_timer_get_time() >= window_end) {
            ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        } else {
            connection = event->connect.conn_handle;
            const struct ble_gap_upd_params parameters = {
                .itvl_min = 9, .itvl_max = 18, .latency = 0, .supervision_timeout = 400,
            };
            ble_gap_update_params(connection, &parameters);
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE: {
        struct ble_gap_conn_desc peer;
        if (window_end && !atomic_load(&stopping) && event->enc_change.status == 0 &&
            event->enc_change.conn_handle == connection &&
            ble_gap_conn_find(connection, &peer) == 0 && peer.sec_state.encrypted) {
            finish_pairing_window();
            ESP_LOGI(TAG, "Bluetooth pairing complete");
        }
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT:
        disconnect();
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    }
    return 0;
}

static void sync_host(void)
{
    if (ble_hs_util_ensure_addr(0) == 0 && ble_hs_id_infer_auto(0, &address_type) == 0) {
        advertise();
    }
}

static void reset_host(int reason)
{
    disconnect();
    ESP_LOGW(TAG, "Bluetooth host reset (%d)", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t workshop_ble_init(void)
{
    transfer_lock = xSemaphoreCreateMutex();
    if (!transfer_lock) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        return err;
    }
    ble_hs_cfg.sync_cb = sync_host;
    ble_hs_cfg.reset_cb = reset_host;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_npl_event_init(&open_event, open_window, NULL);
    if (ble_svc_gap_device_name_set("DualEye") || ble_gatts_count_cfg(services) ||
        ble_gatts_add_svcs(services) || ble_att_set_preferred_mtu(247) ||
        ble_npl_callout_init(&close_event, nimble_port_get_dflt_eventq(), close_window, NULL)) {
        return ESP_FAIL;
    }
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void workshop_ble_open_pairing(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &open_event);
}

bool workshop_ble_pairing_active(void)
{
    return atomic_load(&pairing_active);
}

void workshop_ble_shutdown(void)
{
    atomic_store(&stopping, true);
    atomic_store(&pairing_active, false);
    const int result = nimble_port_stop();
    if (result != 0) {
        ESP_LOGW(TAG, "Bluetooth stop failed (%d)", result);
        return;
    }
    ble_npl_callout_stop(&close_event);
    const esp_err_t err = nimble_port_deinit();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Bluetooth deinit failed: %s", esp_err_to_name(err));
    }
}

void workshop_ble_update(m4_eyes_control_t *control)
{
    xSemaphoreTake(transfer_lock, portMAX_DELAY);
    const transfer_state_t operation = state;
    if (operation == STATE_PREPARING || operation == STATE_COMMITTING) {
        const size_t size = declared_size;
        work_claimed = true;
        xSemaphoreGive(transfer_lock);
        // Erase and switch profiles between frames, outside the NimBLE host task.
        const esp_err_t result = operation == STATE_PREPARING ?
                                 workshop_store_begin(size) : workshop_store_commit();
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Profile transfer failed: %s", esp_err_to_name(result));
        }
        xSemaphoreTake(transfer_lock, portMAX_DELAY);
        work_claimed = false;
        if (abandoned) {
            state = STATE_IDLE;
        } else if (result != ESP_OK) {
            state = STATE_FAILED;
        } else {
            state = operation == STATE_PREPARING ? STATE_RECEIVING : STATE_SAVED;
        }
    }
    *control = live_control;
    live_control.mode_changed = false;
    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        live_control.blink_close_ms[eye] = 0;
    }
    xSemaphoreGive(transfer_lock);
}
