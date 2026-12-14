# BLE Advertisement Specification (Van Sensor Beacons)

Each van sensor is a separate ESP32 board with its own sensors (today: the GPS + environment board). The boards broadcast their readings in BLE advertisements. A receiver does not connect; it only scans. The SolStation Android app is the receiver today.

All boards use the same protocol:
- A board has its own Bluetooth address, sends **one data frame type** (its board type) and the shared **status frame**.
- A new board type needs a new data frame type and nothing else in the protocol.
- Two boards of the same type send the same frame type; the receiver tells them apart by their address.

> **Privacy:** advertisements are plaintext. Any BLE scanner in range (roughly 10–50 m) can read every field, including the GPS position and speed of the van.

## Advertisement

| Parameter | Value |
|---|---|
| PDU type | `ADV_NONCONN_IND` (legacy, non-connectable, non-scannable, no scan response) |
| Interval | 400–450 ms (Kconfig `GEB_ADV_INTERVAL_MS`) |
| Address | Public address of the ESP32 (stable across reboots) |
| Payload | Flags AD + one Manufacturer Specific Data AD, max. 31 bytes |
| Byte order | Little-endian |

Raw advertising data:

| Offset | Bytes | Value | Meaning |
|---|---|---|---|
| 0 | 3 | `02 01 06` | Flags: LE General Discoverable, BR/EDR not supported |
| 3 | 1 | `len` | AD length = 3 + frame length |
| 4 | 1 | `FF` | AD type: Manufacturer Specific Data |
| 5 | 2 | `FF FF` | Company ID 0xFFFF (reserved by the Bluetooth SIG for internal/test use) |
| 7 | ≤ 24 | frame | See below |

Why non-scannable: Android delays the report of a scannable advertisement until it receives the scan response, and drops the advertisement if the response is lost. Non-scannable adverts are reported immediately.

## Frame

Each advertisement carries exactly one frame. All frames start with the same 4-byte header:

| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0 | 2 | bytes | magic | `56 53` ("VS"). Receivers drop company 0xFFFF data without it. |
| 2 | 1 | uint8 | type | Frame type (registry below) |
| 3 | 1 | uint8 | seq | Increments by 1 on each payload refresh (all frame types share the counter), wraps at 255 |

The maximum frame length is 24 bytes (31 − 3 flags − 4 AD header/company ID). Receivers must accept frames that are *longer* than they expect (newer firmware can append fields) and must reject frames that are shorter.

### Frame type registry

| Type | Name | Sender | Length |
|---|---|---|---|
| `0x01` | GPS + environment | `esp32/gps_env_beacon` | 24 |
| `0x02`–`0xEF` | Free for new board types | | |
| `0xF0` | Device status (shared by all sensors) | all | 24 |
| `0xF1`–`0xFF` | Reserved for other shared frames | | |

### `0x01` — GPS + environment (ATGM336H + BME680)

| Offset | Size | Type | Field | Unit | Notes |
|---|---|---|---|---|---|
| 0 | 4 | | header | | type `0x01` |
| 4 | 1 | uint8 | flags | | bit 0 `FIX`, bit 1 `ENV`, bit 2 `GPS_LINK`, bit 3 `ALT`, bits 4–7 reserved (0) |
| 5 | 4 | int32 | latitude | deg×1e7 | valid if `FIX` |
| 9 | 4 | int32 | longitude | deg×1e7 | valid if `FIX` |
| 13 | 2 | uint16 | speed | km/h×100 | valid if `FIX` |
| 15 | 2 | int16 | altitude | m (MSL) | valid if `ALT` |
| 17 | 2 | int16 | temperature | °C×100 | valid if `ENV`; includes Kconfig `GEB_TEMP_OFFSET_CENTI` |
| 19 | 2 | uint16 | humidity | %RH×100 | valid if `ENV`, 0–10000 |
| 21 | 2 | uint16 | pressure | hPa×10 | valid if `ENV` |
| 23 | 1 | uint8 | satellites | count | valid if `GPS_LINK` (satellites used, from GGA) |

Flags:
- `GPS_LINK`: the ESP32 received a valid NMEA sentence in the last 5 s (the GPS module is alive).
- `FIX`: an RMC sentence with status `A` arrived in the last 3 s.
- `ALT`: only together with `FIX`: a GGA sentence with a fix arrived in the last 3 s. RMC reports the fix before GGA reports the altitude, so `FIX` without `ALT` is normal for a few seconds.
- `ENV`: a plausible BME680 reading (−40…85 °C, 0…100 %RH, 300…1100 hPa) is less than 10 s old.

Fields whose flag is clear are 0. The firmware refreshes the frame every 2 s (Kconfig `GEB_REFRESH_MS`).

### `0xF0` — Device status

Replaces one data frame: the first time 2 refreshes after boot (~4 s), then every 15th refresh (~30 s, Kconfig `GEB_STATUS_EVERY`).

| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0 | 4 | | header | type `0xF0` |
| 4 | 1 | uint8 | fw_version | |
| 5 | 1 | uint8 | reset_reason | Code of the last reset (table below) |
| 6 | 4 | uint32 | uptime_s | Seconds since boot |
| 10 | 2 | uint16 | boot_count | Persistent (NVS) |
| 12 | 2 | uint16 | wdt_resets | Persistent: interrupt, task and other watchdog resets |
| 14 | 2 | uint16 | panic_resets | Persistent: panics and CPU lockups |
| 16 | 2 | uint16 | brownout_resets | Persistent: brownouts and power glitches |
| 18 | 2 | uint16 | sw_resets | Persistent: `esp_restart()` calls (supervisor restarts) |
| 20 | 1 | uint8 | ble_recoveries | Since boot: NimBLE host resets and advertising errors |
| 21 | 1 | uint8 | sensor0_recoveries | Since boot; the board type defines the sensor. Type `0x01`: GPS UART reopen / baud rate changes |
| 22 | 1 | uint8 | sensor1_recoveries | Since boot; the board type defines the sensor. Type `0x01`: BME680 I2C bus resets |
| 23 | 1 | uint8 | primary_type | The data frame type (board type) this board sends. Receivers use it to route the status frame. |

Counters saturate at their maximum value. Reset reason codes (stable across ESP-IDF releases):

| Code | Reason | Code | Reason |
|---|---|---|---|
| 0 | Unknown | 6 | Task watchdog |
| 1 | Power-on | 7 | Other watchdog |
| 2 | External reset | 8 | Deep sleep wake-up |
| 3 | Software restart | 9 | Brownout |
| 4 | Panic | 10 | Other |
| 5 | Interrupt watchdog | | |

In the van, "Power-on" is the normal reason (ignition on). Codes 4–7 point to a firmware problem; code 9 to a weak supply.

## Golden test vectors

The firmware host tests (`esp32/host_test/test_main.c`) and the Android tests (`VanBeaconTest.kt`) use the same vectors. Change them together.

| Description | Hex |
|---|---|
| GPS frame, seq 0x2A: 48.1173, 11.5166667, 41.48 km/h, 545 m, 21.53 °C, 45.67 %, 1013.3 hPa, 8 sats | `5653012a0f081eae1ccb4ddd06341021026908d711952708` |
| Same, but no altitude yet (`ALT` clear) | `5653012a07081eae1ccb4ddd06341000006908d711952708` |
| GPS frame, seq 0: GPS link only, no fix, no BME680, 8 sats | `565301000400000000000000000000000000000000000008` |
| Status, seq 0x10: fw 1, task watchdog, uptime 3725 s, boots 42, wdt 3, panic 1, brownout 7, sw 2, ble 4, sensors 5/6, primary 0x01 | `5653f01001068d0e00002a00030001000700020004050601` |
| Full advertising data with the first GPS frame | `0201061bffffff5653012a0f081eae1ccb4ddd06341021026908d711952708` |

## Android receiver (SolStation)

- `BeaconScanner` runs **one** continuous scan for all boards, with a hardware `ScanFilter` (manufacturer data, company 0xFFFF, data `56 53` with mask `FF FF`), `SCAN_MODE_BALANCED`, `CALLBACK_TYPE_ALL_MATCHES`. The filter keeps the scan alive with the screen off.
- It parses the raw AD structures (`ScanRecord.getBytes()`), not `getManufacturerSpecificData()`, so that more than one frame per packet is possible.
- Android silently downgrades a scan that runs for 30 min to opportunistic and silently blocks more than 5 scan starts in 30 s. The scanner therefore restarts every 20 min, after 2 min without packets, after `onScanFailed` (backoff 5–60 s) and when Bluetooth turns on, with at least 7 s between starts.
- Each board type has its own pipeline that collects `BeaconScanner.packets` and ignores the frames of other boards. Status frames go to the pipeline whose type matches `primary_type`. The scanner logs a frame type that the app cannot decode once.
- `GpsBeaconPipeline` (type `0x01`) uses the board with the configured MAC address. If the MAC is blank, it locks to the first beacon it sees and changes only after 30 s without packets from it.
- Link states: no packet for 30 s → *Standby* (van ignition off, normal); packets with the same `seq` for 30 s → *Error* "frozen" (the BLE controller advertises, but the firmware no longer updates the data).
- InfluxDB: data at most every 15 s to measurement `<GPS name>` (default `BLE_ESP`, same field names and types as the previous GATT client: `lat`, `lon`, `speed` float, `alt`, `satellites` int, `temperature`, `humidity`, `pressure` float, plus `gps_fix` and `rssi` int); status every 5 min (and at once on a new boot) to `<GPS name>_status`. Tags: `__device` = MAC, `__client` = `VanBeacon`.

## Adding a new sensor board

1. Pick the next free type in the registry above and add a row and a layout table to this file.
2. Firmware: start a new ESP-IDF project next to `esp32/gps_env_beacon`, reuse `esp32/components/van_beacon` (`vb_adv_set_frame`, `vb_frame_build_status`, `vb_diag_*`), and set `primary_type` in the status frame to the new type. Keep the frame ≤ 24 bytes and use flags for "value valid" instead of magic values.
3. Android: add a `TYPE_` constant (also to `KNOWN_TYPES`) and a decoder to `VanBeacon.kt`, golden-vector tests to `VanBeaconTest.kt`, a pipeline (like `GpsBeaconPipeline`) that collects `BeaconScanner.packets`, and a settings section (enable switch, optional MAC, measurement name). In `SolarMonitorService`, start the shared scan also when the new pipeline is enabled, and add the pipeline to `pollBeaconsOnce`. Do not start a second scan: the existing filter matches all "VS" frames.
