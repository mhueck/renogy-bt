/*
 * Van sensor beacon frames. BLE_ADVERTISEMENT_SPEC.md in the repository root gives the format.
 *
 * This header has no ESP-IDF dependency. The host unit tests in esp32/host_test compile it with gcc.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Manufacturer Specific Data with company ID 0xFFFF. The Bluetooth SIG reserves this ID for internal use. */
#define VB_COMPANY_ID 0xFFFFu
#define VB_MAGIC_0 0x56u /* 'V' */
#define VB_MAGIC_1 0x53u /* 'S' */

#define VB_HEADER_LEN 4u
/* A legacy advertisement has 31 bytes. The flags AD uses 3 bytes, the AD header and company ID use 4 bytes. */
#define VB_FRAME_MAX_LEN 24u
#define VB_ADV_MAX_LEN 31u

/* Frame types. 0x01..0xEF are sensor data frames, 0xF0..0xFF are frames that all devices share. */
#define VB_TYPE_GPS_ENV 0x01u
#define VB_TYPE_STATUS 0xF0u

#define VB_STATUS_FRAME_LEN 24u

/* Reset reason codes in the status frame. These values stay the same in all ESP-IDF releases. */
typedef enum {
    VB_RESET_UNKNOWN = 0,
    VB_RESET_POWER_ON = 1,
    VB_RESET_EXTERNAL = 2,
    VB_RESET_SOFTWARE = 3,
    VB_RESET_PANIC = 4,
    VB_RESET_INT_WDT = 5,
    VB_RESET_TASK_WDT = 6,
    VB_RESET_OTHER_WDT = 7,
    VB_RESET_DEEP_SLEEP = 8,
    VB_RESET_BROWNOUT = 9,
    VB_RESET_OTHER = 10,
} vb_reset_code_t;

typedef struct {
    uint8_t fw_version;
    uint8_t reset_code; /* vb_reset_code_t of the last reset */
    uint32_t uptime_s;
    uint16_t boot_count;
    uint16_t wdt_resets;
    uint16_t panic_resets;
    uint16_t brownout_resets;
    uint16_t sw_resets;
    uint8_t ble_recoveries;
    uint8_t sensor_recoveries[2]; /* The data frame type of the device defines the two sensors. */
    uint8_t primary_type;         /* The data frame type that this device sends */
} vb_status_t;

static inline void vb_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline void vb_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static inline void vb_put_i16(uint8_t *p, int16_t v)
{
    vb_put_u16(p, (uint16_t)v);
}

static inline void vb_put_i32(uint8_t *p, int32_t v)
{
    vb_put_u32(p, (uint32_t)v);
}

static inline uint8_t vb_sat_u8(uint32_t v)
{
    return v > 0xFFu ? 0xFFu : (uint8_t)v;
}

static inline uint16_t vb_sat_u16(uint32_t v)
{
    return v > 0xFFFFu ? 0xFFFFu : (uint16_t)v;
}

/** Write the 4-byte frame header. Returns VB_HEADER_LEN. `out` must have space for VB_HEADER_LEN bytes. */
size_t vb_frame_put_header(uint8_t *out, uint8_t type, uint8_t seq);

/** Encode a status frame. Returns the frame length, or 0 if `cap` is too small. */
size_t vb_frame_build_status(uint8_t *out, size_t cap, uint8_t seq, const vb_status_t *st);

/**
 * Encode the full legacy advertising data: the flags AD and then the manufacturer AD that holds `frame`.
 * Returns the length, or 0 if the frame is too long or `cap` is too small.
 */
size_t vb_adv_data_build(uint8_t *out, size_t cap, const uint8_t *frame, size_t frame_len);

#ifdef __cplusplus
}
#endif
