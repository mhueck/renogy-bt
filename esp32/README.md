# Van sensor beacons (ESP32)

ESP-IDF firmware for the van sensor boards. Each board is a separate ESP32 with its own sensors and its own ESP-IDF project, and broadcasts its readings in BLE advertisements. The format is in [`../BLE_ADVERTISEMENT_SPEC.md`](../BLE_ADVERTISEMENT_SPEC.md); the SolStation Android app receives them.

| Path | Content |
|---|---|
| `components/van_beacon/` | Shared code for all boards: frame encoding, NimBLE advertiser, reset reason and reset counters (NVS) |
| `gps_env_beacon/` | Board type `0x01`, GPS + environment: ATGM336H (NMEA, UART) + BME680 (I2C) |
| `host_test/` | Unit tests for the parts without ESP-IDF dependency (NMEA parser, frame encoding, BME680 compensation), runs on the PC |

## GPS + environment beacon

Targets: **ESP32-H2** (default), ESP32-C3, ESP32-C6. All three have BLE 5 and enough RAM; the H2 has no Wi-Fi, which is not needed. The same source code builds for all three; only the default pins differ.

### Wiring

| Signal | Module pin | ESP32-H2 | ESP32-C3 | ESP32-C6 |
|---|---|---|---|---|
| GPS data | ATGM336H `TX` | GPIO 4 | GPIO 4 | GPIO 6 |
| GPS config (optional) | ATGM336H `RX` | not connected | not connected | not connected |
| I2C data | BME680 `SDA` | GPIO 10 | GPIO 6 | GPIO 18 |
| I2C clock | BME680 `SCL` | GPIO 11 | GPIO 7 | GPIO 19 |
| Power | `VCC` of both | 3V3 | 3V3 | 3V3 |
| Ground | `GND` of both | GND | GND | GND |

- Change the pins with `idf.py menuconfig` → *GPS/Env beacon*. The defaults avoid strapping, USB and flash pins.
- The firmware only reads from the GPS; `GEB_GPS_TX_GPIO` is -1. It detects the baud rate automatically (9600 default, then 115200, 38400, 57600, 19200, 4800).
- The BME680 can have I2C address 0x76 or 0x77 (`SDO` pin); the firmware tries both. On most breakout boards, `CS` must stay unconnected (pulled up) for I2C mode.
- The internal pull-ups are on (`GEB_I2C_INTERNAL_PULLUPS`). They are enough for short wires and the pull-ups that most BME680 breakouts have. For long wires, add 4.7 kΩ to 3V3.

### Installation in the van

- **Power:** the board runs from the switched ignition supply. Use an automotive-grade 12 V → 5 V buck converter (rated for load dump / cranking dips), and feed 5 V to the USB or 5V pin of the board. The firmware is designed for hard power cuts: it writes to flash only once per boot (reset counters in NVS, which is power-fail safe).
- **GPS hot start:** keep the backup battery or supercap of the ATGM336H module in place (or feed its `V_BCKP` pin from a permanent 3.3 V supply). Then the module keeps the satellite data while the ignition is off, and gets a fix in seconds instead of 30+ s.
- **BME680:** mount it away from the ESP32, the GPS module and the buck converter, with free air flow. Self-heating of nearby parts reads as a too-high temperature. Correct a constant offset with `GEB_TEMP_OFFSET_CENTI` (°C×100, for example `-150` for −1.5 °C). The gas heater stays off (no IAQ value, no self-heating).
- **Privacy:** the advertisements are plaintext. Anyone with a BLE scanner in range can read the position and speed of the van.

### Build and flash

ESP-IDF **v6.1** is necessary (tested with v6.1.1). The installation on this machine is in `~/esp/esp-idf-v6.1.1`, tools in `~/.espressif`.

```bash
. ~/esp/esp-idf-v6.1.1/export.sh          # once per shell
cd esp32/gps_env_beacon
idf.py set-target esp32h2                  # or esp32c3 / esp32c6; once, deletes sdkconfig
idf.py build
idf.py -p /dev/ttyACM0 flash monitor       # Ctrl+] ends the monitor
```

Notes:
- `export.sh` aborts if OpenOCD or esp-clangd are missing. OpenOCD needs `libusb-1.0` (`sudo pacman -S libusb` / `sudo apt install libusb-1.0-0`); then run `~/esp/esp-idf-v6.1.1/install.sh esp32h2,esp32c3,esp32c6` again. OpenOCD is only for JTAG debugging; `idf.py flash` uses esptool.
- Boards with native USB (USB Serial/JTAG) show up as `/dev/ttyACM*`, boards with a USB-UART bridge as `/dev/ttyUSB*`. Your user must be in the `uucp` (Arch) or `dialout` (Debian/Ubuntu) group. On WSL2, attach the USB device with `usbipd` first.
- `sdkconfig.defaults` holds the required settings (legacy advertising, watchdogs, ...). After a change to it, delete `sdkconfig` (or run `idf.py set-target` again).

Expected serial output: one summary line every 30 s, for example

```
I (30012) beacon: gps link=1 fix=1 sats=9 lat=48.117300 lon=11.516667 speed=0.0 km/h | env valid=1 T=21.53 C H=45.7 % P=1013.3 hPa | recoveries gps=0 env=0 ble=0
```

### Fail-safes

The device runs for minutes to hours and loses power without warning. It must start reliably and never hang.

| Layer | Mechanism | Effect |
|---|---|---|
| Hardware | Brownout detector | Reset on supply dips (cranking); counted as `brownout_resets` |
| Boot | Bootloader RTC watchdog (9 s) | Reset if the boot hangs |
| Runtime | Task watchdog (10 s) on the main, GPS and sensor tasks + IDLE task | Panic and reboot if a task hangs or the CPU is starved |
| Runtime | Interrupt watchdog (800 ms), stack canaries, panic → reboot | Reboot on lock-ups and memory corruption |
| BLE | NimBLE host reset callback, advertising restart on error | Recovers the BLE stack without reboot; counted as `ble_recoveries` |
| BLE | Supervisor: advertising data not accepted for 30 s → `esp_restart()` | Last resort; counted as `sw_resets` |
| GPS | UART reopen after errors or 5 s without bytes (backoff to 60 s), baud rate search on garbage | Recovers from loose wires and module resets |
| BME680 | Bus close/reopen after 3 failed reads (backoff 1–30 s), plausibility check | Recovers from I2C bus hangs |
| Data | Freshness: fix < 3 s, GPS link < 5 s, BME680 < 10 s | Stale values are flagged as invalid instead of repeated |
| Diagnostics | Status frame every ~30 s with reset reason, boot/reset counters (NVS), recovery counters | Visible in the Android app and in InfluxDB (`<name>_status`) |
| Receiver | Android app flags "frozen" if the sequence number stops for 30 s | Catches a firmware hang that the BLE controller hides |

### Host tests

```bash
make -C esp32/host_test        # gcc with -Werror, AddressSanitizer and UBSan
```

The tests cover the NMEA parser (checksums, coordinates, RMC/GGA, malformed input), the frame encoding (golden vectors shared with the Android tests), and the BME680 compensation.

## Adding a new sensor board

See *Adding a new sensor board* in [`../BLE_ADVERTISEMENT_SPEC.md`](../BLE_ADVERTISEMENT_SPEC.md). In short: copy `gps_env_beacon` as a template for a new project (for example `esp32/water_tank_beacon`), keep `components/van_beacon`, register a new frame type, and add a decoder and a pipeline in the Android app. The fail-safes in `components/van_beacon` and `sdkconfig.defaults` (watchdogs, brownout, BLE supervisor, reset counters) carry over; the sensor tasks need their own recovery logic, like `gps.c` and `env.c`.
