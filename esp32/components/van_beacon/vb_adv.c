#include "vb_adv.h"

#include <stdatomic.h>

#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "vb_frame.h"

static const char *TAG = "vb_adv";

static atomic_bool s_synced;
static atomic_uint s_recoveries;
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static uint16_t s_interval_ms = 400;

static void on_sync(void)
{
    /* The public address comes from eFuse. It does not change, thus the receiver can identify the device. */
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) {
        rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable BLE address (rc=%d)", rc);
        return;
    }
    uint8_t addr[6] = {0};
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "BLE host synced, address %02X:%02X:%02X:%02X:%02X:%02X", addr[5], addr[4], addr[3], addr[2],
             addr[1], addr[0]);
    atomic_store(&s_synced, true);
}

static void on_reset(int reason)
{
    /* The host resets itself and the controller after a fatal HCI error. on_sync occurs when it is ready. */
    atomic_store(&s_synced, false);
    atomic_fetch_add(&s_recoveries, 1);
    ESP_LOGW(TAG, "BLE host reset, reason %d", reason);
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type == BLE_GAP_EVENT_ADV_COMPLETE) {
        /* The advertising has no duration, thus this event shows an error. The next update starts it again. */
        ESP_LOGW(TAG, "advertising stopped, reason %d", event->adv_complete.reason);
    }
    return 0;
}

esp_err_t vb_adv_init(uint16_t interval_ms)
{
    s_interval_ms = interval_ms;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

bool vb_adv_is_synced(void)
{
    return atomic_load(&s_synced);
}

uint32_t vb_adv_recoveries(void)
{
    return atomic_load(&s_recoveries);
}

esp_err_t vb_adv_set_frame(const uint8_t *frame, size_t len)
{
    if (!atomic_load(&s_synced)) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t adv[VB_ADV_MAX_LEN];
    const size_t adv_len = vb_adv_data_build(adv, sizeof(adv), frame, len);
    if (adv_len == 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    int rc = ble_gap_adv_set_data(adv, (int)adv_len);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gap_adv_set_data: rc=%d", rc);
        goto recover;
    }

    if (!ble_gap_adv_active()) {
        struct ble_gap_adv_params params = {0};
        /* Non-connectable and not scannable (ADV_NONCONN_IND). Android then reports each advertisement
         * without a wait for a scan response. */
        params.conn_mode = BLE_GAP_CONN_MODE_NON;
        params.disc_mode = BLE_GAP_DISC_MODE_NON;
        params.itvl_min = BLE_GAP_ADV_ITVL_MS(s_interval_ms);
        params.itvl_max = BLE_GAP_ADV_ITVL_MS(s_interval_ms + 50u);
        rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
        if (rc != 0) {
            ESP_LOGW(TAG, "ble_gap_adv_start: rc=%d", rc);
            goto recover;
        }
        ESP_LOGI(TAG, "advertising started, interval %u ms", (unsigned)s_interval_ms);
    }
    return ESP_OK;

recover:
    /* The next call starts the advertising again with new parameters. */
    atomic_fetch_add(&s_recoveries, 1);
    if (ble_gap_adv_active()) {
        (void)ble_gap_adv_stop();
    }
    return ESP_FAIL;
}
