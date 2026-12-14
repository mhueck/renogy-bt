package net.mhu.solstation.ble.beacon

/**
 * Decoder for the van sensor beacon frames: Manufacturer Specific Data with company ID 0xFFFF and the
 * magic bytes "VS". BLE_ADVERTISEMENT_SPEC.md in the repository root gives the format.
 *
 * Each van sensor is a different ESP32 board. A board sends one data frame type and the shared status frame.
 * To add a board type:
 *  1. Add a TYPE_ constant and put it in [KNOWN_TYPES].
 *  2. Add a decoder that returns a reading with `toFields()`.
 *  3. Add a pipeline that collects BeaconScanner.packets (see GpsBeaconPipeline).
 */
object VanBeacon {
    const val COMPANY_ID = 0xFFFF
    const val MAGIC_0: Byte = 0x56 // 'V'
    const val MAGIC_1: Byte = 0x53 // 'S'
    const val HEADER_LEN = 4

    const val TYPE_GPS_ENV = 0x01
    const val TYPE_STATUS = 0xF0

    const val GPS_ENV_LEN = 24
    const val STATUS_LEN = 24

    /** The frame types that this app version can decode. */
    val KNOWN_TYPES: Set<Int> = setOf(TYPE_GPS_ENV, TYPE_STATUS)

    const val FLAG_FIX = 0x01
    const val FLAG_ENV = 0x02
    const val FLAG_GPS_LINK = 0x04
    const val FLAG_ALT = 0x08

    /** Manufacturer data prefix and mask for an Android ScanFilter (the bytes after the company ID). */
    val FILTER_DATA = byteArrayOf(MAGIC_0, MAGIC_1)
    val FILTER_MASK = byteArrayOf(0xFF.toByte(), 0xFF.toByte())

    /** One frame: the manufacturer data after the company ID, header included. */
    class Frame(val type: Int, val seq: Int, val bytes: ByteArray)

    data class GpsEnvReading(
        val seq: Int,
        val fix: Boolean,
        val envValid: Boolean,
        val gpsLink: Boolean,
        val lat: Double?,
        val lon: Double?,
        val speedKmh: Double?,
        val altitudeM: Int?,
        val satellites: Int?,
        val temperatureC: Double?,
        val humidityPct: Double?,
        val pressureHpa: Double?
    ) {
        /**
         * Field map for InfluxDB and the dashboard. The names and the value types are the same as the
         * previous GATT client, because InfluxDB rejects a field whose type changes.
         */
        fun toFields(): Map<String, Any?> {
            val m = LinkedHashMap<String, Any?>()
            if (fix) {
                m["lat"] = lat
                m["lon"] = lon
                altitudeM?.let { m["alt"] = it }
                m["speed"] = speedKmh
            }
            if (gpsLink) {
                m["satellites"] = satellites
            }
            m["gps_fix"] = if (fix) 1 else 0
            if (envValid) {
                m["temperature"] = temperatureC
                m["humidity"] = humidityPct
                m["pressure"] = pressureHpa
            }
            return m
        }
    }

    data class DeviceStatus(
        val seq: Int,
        val fwVersion: Int,
        val resetCode: Int,
        val uptimeSeconds: Long,
        val bootCount: Int,
        val wdtResets: Int,
        val panicResets: Int,
        val brownoutResets: Int,
        val swResets: Int,
        val bleRecoveries: Int,
        val sensorRecoveries0: Int,
        val sensorRecoveries1: Int,
        val primaryType: Int
    ) {
        fun toFields(): Map<String, Any?> = linkedMapOf(
            "fw_version" to fwVersion,
            "reset_reason" to resetCode,
            "uptime_s" to uptimeSeconds,
            "boot_count" to bootCount,
            "wdt_resets" to wdtResets,
            "panic_resets" to panicResets,
            "brownout_resets" to brownoutResets,
            "sw_resets" to swResets,
            "ble_recoveries" to bleRecoveries,
            "sensor0_recoveries" to sensorRecoveries0,
            "sensor1_recoveries" to sensorRecoveries1
        )
    }

    /**
     * Walks the AD structures of a raw advertisement (ScanRecord.getBytes(), which can also contain the scan
     * response) and returns each van sensor frame in it.
     */
    fun extractFrames(raw: ByteArray?): List<Frame> {
        if (raw == null) return emptyList()
        val frames = ArrayList<Frame>(2)
        var i = 0
        while (i < raw.size) {
            val len = raw[i].toInt() and 0xFF
            if (len == 0) break // Zero padding after the last structure
            val end = i + 1 + len
            if (end > raw.size) break // Truncated structure
            val type = raw[i + 1].toInt() and 0xFF
            if (type == 0xFF && len >= 3) {
                val company = (raw[i + 2].toInt() and 0xFF) or ((raw[i + 3].toInt() and 0xFF) shl 8)
                if (company == COMPANY_ID) {
                    parseManufacturerData(raw.copyOfRange(i + 4, end))?.let { frames.add(it) }
                }
            }
            i = end
        }
        return frames
    }

    /** Parse manufacturer data without the company ID. Returns null if it is not a van sensor frame. */
    fun parseManufacturerData(data: ByteArray): Frame? {
        if (data.size < HEADER_LEN || data[0] != MAGIC_0 || data[1] != MAGIC_1) return null
        return Frame(type = data[2].toInt() and 0xFF, seq = data[3].toInt() and 0xFF, bytes = data)
    }

    fun decodeGpsEnv(frame: Frame): GpsEnvReading? {
        if (frame.type != TYPE_GPS_ENV || frame.bytes.size < GPS_ENV_LEN) return null
        val b = frame.bytes
        val flags = u8(b, 4)
        val fix = flags and FLAG_FIX != 0
        val env = flags and FLAG_ENV != 0
        val link = flags and FLAG_GPS_LINK != 0
        val alt = fix && flags and FLAG_ALT != 0
        return GpsEnvReading(
            seq = frame.seq,
            fix = fix,
            envValid = env,
            gpsLink = link,
            lat = if (fix) i32(b, 5) / 1e7 else null,
            lon = if (fix) i32(b, 9) / 1e7 else null,
            speedKmh = if (fix) u16(b, 13) / 100.0 else null,
            altitudeM = if (alt) i16(b, 15) else null,
            satellites = if (link) u8(b, 23) else null,
            temperatureC = if (env) i16(b, 17) / 100.0 else null,
            humidityPct = if (env) u16(b, 19) / 100.0 else null,
            pressureHpa = if (env) u16(b, 21) / 10.0 else null
        )
    }

    fun decodeStatus(frame: Frame): DeviceStatus? {
        if (frame.type != TYPE_STATUS || frame.bytes.size < STATUS_LEN) return null
        val b = frame.bytes
        return DeviceStatus(
            seq = frame.seq,
            fwVersion = u8(b, 4),
            resetCode = u8(b, 5),
            uptimeSeconds = u32(b, 6),
            bootCount = u16(b, 10),
            wdtResets = u16(b, 12),
            panicResets = u16(b, 14),
            brownoutResets = u16(b, 16),
            swResets = u16(b, 18),
            bleRecoveries = u8(b, 20),
            sensorRecoveries0 = u8(b, 21),
            sensorRecoveries1 = u8(b, 22),
            primaryType = u8(b, 23)
        )
    }

    fun isKnownType(type: Int): Boolean = type in KNOWN_TYPES

    fun resetReasonLabel(code: Int): String = when (code) {
        1 -> "Power-on"
        2 -> "External reset"
        3 -> "Software restart"
        4 -> "Panic"
        5 -> "Interrupt watchdog"
        6 -> "Task watchdog"
        7 -> "Other watchdog"
        8 -> "Deep sleep"
        9 -> "Brownout"
        10 -> "Other"
        else -> "Unknown"
    }

    fun frameTypeLabel(type: Int): String = when (type) {
        TYPE_GPS_ENV -> "GPS/Env beacon"
        TYPE_STATUS -> "Van sensor status"
        else -> "Van sensor (type 0x%02X)".format(type)
    }

    private fun u8(b: ByteArray, o: Int): Int = b[o].toInt() and 0xFF
    private fun u16(b: ByteArray, o: Int): Int = u8(b, o) or (u8(b, o + 1) shl 8)
    private fun i16(b: ByteArray, o: Int): Int = u16(b, o).toShort().toInt()
    private fun u32(b: ByteArray, o: Int): Long =
        (u16(b, o).toLong() or (u16(b, o + 2).toLong() shl 16))
    private fun i32(b: ByteArray, o: Int): Int = u32(b, o).toInt()
}
