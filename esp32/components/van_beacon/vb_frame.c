#include "vb_frame.h"

#include <string.h>

size_t vb_frame_put_header(uint8_t *out, uint8_t type, uint8_t seq)
{
    out[0] = VB_MAGIC_0;
    out[1] = VB_MAGIC_1;
    out[2] = type;
    out[3] = seq;
    return VB_HEADER_LEN;
}

size_t vb_frame_build_status(uint8_t *out, size_t cap, uint8_t seq, const vb_status_t *st)
{
    if (cap < VB_STATUS_FRAME_LEN) {
        return 0;
    }
    vb_frame_put_header(out, VB_TYPE_STATUS, seq);
    out[4] = st->fw_version;
    out[5] = st->reset_code;
    vb_put_u32(&out[6], st->uptime_s);
    vb_put_u16(&out[10], st->boot_count);
    vb_put_u16(&out[12], st->wdt_resets);
    vb_put_u16(&out[14], st->panic_resets);
    vb_put_u16(&out[16], st->brownout_resets);
    vb_put_u16(&out[18], st->sw_resets);
    out[20] = st->ble_recoveries;
    out[21] = st->sensor_recoveries[0];
    out[22] = st->sensor_recoveries[1];
    out[23] = st->primary_type;
    return VB_STATUS_FRAME_LEN;
}

size_t vb_adv_data_build(uint8_t *out, size_t cap, const uint8_t *frame, size_t frame_len)
{
    const size_t total = 3u + 4u + frame_len;
    if (frame_len > VB_FRAME_MAX_LEN || total > VB_ADV_MAX_LEN || cap < total) {
        return 0;
    }
    /* Flags AD: LE General Discoverable, BR/EDR not supported. */
    out[0] = 0x02;
    out[1] = 0x01;
    out[2] = 0x06;
    /* Manufacturer Specific Data AD: length, type 0xFF, company ID (little-endian), frame. */
    out[3] = (uint8_t)(1u + 2u + frame_len);
    out[4] = 0xFF;
    vb_put_u16(&out[5], (uint16_t)VB_COMPANY_ID);
    memcpy(&out[7], frame, frame_len);
    return total;
}
