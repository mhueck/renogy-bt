/*
 * Non-connectable legacy BLE advertising with NimBLE, with recovery from controller and host errors.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the NimBLE host and controller. Advertising starts with the first call to vb_adv_set_frame.
 *
 * @param interval_ms  Advertising interval. The controller adds a random delay of 0..10 ms to each event.
 */
esp_err_t vb_adv_init(uint16_t interval_ms);

/**
 * Advertise `frame` from now on. Call this function from the application task, not from the NimBLE host task.
 *
 * Each call sends one HCI command to the controller. The command is thus also a liveness check of the
 * controller. If the command gives an error, the function stops the advertising, and the next call
 * starts it again.
 *
 * @return ESP_OK if the controller accepted the data and advertises.
 *         ESP_ERR_INVALID_STATE if the host is not synchronized with the controller.
 *         ESP_FAIL if the controller rejected the data or did not start to advertise.
 */
esp_err_t vb_adv_set_frame(const uint8_t *frame, size_t len);

/** Returns true when the host and the controller are synchronized. */
bool vb_adv_is_synced(void);

/** Returns the number of host resets and advertising restarts since boot. */
uint32_t vb_adv_recoveries(void);

#ifdef __cplusplus
}
#endif
