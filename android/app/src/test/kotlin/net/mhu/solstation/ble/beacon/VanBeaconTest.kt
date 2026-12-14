package net.mhu.solstation.ble.beacon

import net.mhu.solstation.service.GpsBeaconPipeline
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The golden frames are the same as in esp32/host_test/test_main.c. If you change the frame format,
 * change the two tests together.
 */
class VanBeaconTest {

    private fun hex(s: String): ByteArray = ByteArray(s.length / 2) { i ->
        s.substring(2 * i, 2 * i + 2).toInt(16).toByte()
    }

    private val gpsFrameHex = "5653012a0f081eae1ccb4ddd06341021026908d711952708"
    private val statusFrameHex = "5653f01001068d0e00002a00030001000700020004050601"
    private val advHex = "0201061bffffff$gpsFrameHex"

    @Test
    fun extractFrames_findsFrameInLegacyAdvertisementWithZeroPadding() {
        val raw = hex(advHex) + ByteArray(31) // Android pads ScanRecord.getBytes() to 62 bytes
        val frames = VanBeacon.extractFrames(raw)
        assertEquals(1, frames.size)
        assertEquals(VanBeacon.TYPE_GPS_ENV, frames[0].type)
        assertEquals(0x2A, frames[0].seq)
        assertEquals(24, frames[0].bytes.size)
    }

    @Test
    fun extractFrames_ignoresOtherCompaniesOtherMagicAndTruncatedData() {
        // Company 0x004C (Apple) with the same payload
        assertTrue(VanBeacon.extractFrames(hex("0201061bff4c00$gpsFrameHex")).isEmpty())
        // Company 0xFFFF, but magic "XX"
        assertTrue(VanBeacon.extractFrames(hex("0201060dffffff58580100000000000000")).isEmpty())
        // Length byte points past the end
        assertTrue(VanBeacon.extractFrames(hex("0201061bffffff5653012a07")).isEmpty())
        assertTrue(VanBeacon.extractFrames(null).isEmpty())
        assertTrue(VanBeacon.extractFrames(ByteArray(0)).isEmpty())
    }

    @Test
    fun extractFrames_readsFramesFromAdvertisementAndScanResponse() {
        val scanResponse = "1bffffff$statusFrameHex" + "05094e616d65" // + Complete Local Name "Name"
        val frames = VanBeacon.extractFrames(hex(advHex + scanResponse))
        assertEquals(listOf(VanBeacon.TYPE_GPS_ENV, VanBeacon.TYPE_STATUS), frames.map { it.type })
    }

    @Test
    fun decodeGpsEnv_matchesFirmwareGoldenFrame() {
        val frame = VanBeacon.parseManufacturerData(hex(gpsFrameHex))
        assertNotNull(frame)
        val r = VanBeacon.decodeGpsEnv(frame!!)!!
        assertTrue(r.fix)
        assertTrue(r.envValid)
        assertTrue(r.gpsLink)
        assertEquals(48.1173, r.lat!!, 1e-7)
        assertEquals(11.5166667, r.lon!!, 1e-7)
        assertEquals(41.48, r.speedKmh!!, 1e-9)
        assertEquals(545, r.altitudeM)
        assertEquals(21.53, r.temperatureC!!, 1e-9)
        assertEquals(45.67, r.humidityPct!!, 1e-9)
        assertEquals(1013.3, r.pressureHpa!!, 1e-9)
        assertEquals(8, r.satellites)
    }

    @Test
    fun gpsEnvFields_keepTheInfluxFieldTypesOfThePreviousClient() {
        val r = VanBeacon.decodeGpsEnv(VanBeacon.parseManufacturerData(hex(gpsFrameHex))!!)!!
        val f = r.toFields()
        assertTrue(f["lat"] is Double)
        assertTrue(f["lon"] is Double)
        assertTrue(f["speed"] is Double)
        assertTrue(f["alt"] is Int)
        assertTrue(f["satellites"] is Int)
        assertTrue(f["temperature"] is Double)
        assertTrue(f["humidity"] is Double)
        assertTrue(f["pressure"] is Double)
        assertEquals(1, f["gps_fix"])
    }

    @Test
    fun decodeGpsEnv_fixWithoutAltitude_omitsOnlyTheAltitude() {
        val r = VanBeacon.decodeGpsEnv(
            VanBeacon.parseManufacturerData(hex("5653012a07081eae1ccb4ddd06341000006908d711952708"))!!
        )!!
        assertTrue(r.fix)
        assertNull(r.altitudeM)
        assertEquals(48.1173, r.lat!!, 1e-7)
        val f = r.toFields()
        assertFalse(f.containsKey("alt"))
        assertTrue(f.containsKey("lat"))
    }

    @Test
    fun decodeGpsEnv_withoutFixAndEnvironment_omitsTheValues() {
        val frame = VanBeacon.parseManufacturerData(hex("565301000400000000000000000000000000000000000008"))!!
        val r = VanBeacon.decodeGpsEnv(frame)!!
        assertFalse(r.fix)
        assertFalse(r.envValid)
        assertTrue(r.gpsLink)
        assertNull(r.lat)
        assertNull(r.temperatureC)
        assertEquals(8, r.satellites)
        val f = r.toFields()
        assertFalse(f.containsKey("lat"))
        assertFalse(f.containsKey("temperature"))
        assertEquals(0, f["gps_fix"])
        assertEquals(8, f["satellites"])
    }

    @Test
    fun decodeGpsEnv_negativeCoordinatesAndTemperature() {
        val b = hex(gpsFrameHex)
        // lat -33.9155183 = 0xEBC8E711 (little-endian 11 E7 C8 EB), temperature -5.25 = -525 = 0xFDF3
        b[5] = 0x11; b[6] = 0xE7.toByte(); b[7] = 0xC8.toByte(); b[8] = 0xEB.toByte()
        b[17] = 0xF3.toByte(); b[18] = 0xFD.toByte()
        val r = VanBeacon.decodeGpsEnv(VanBeacon.parseManufacturerData(b)!!)!!
        assertEquals(-33.9155183, r.lat!!, 1e-7)
        assertEquals(-5.25, r.temperatureC!!, 1e-9)
    }

    @Test
    fun decodeGpsEnv_rejectsShortFrameAndWrongType() {
        assertNull(VanBeacon.decodeGpsEnv(VanBeacon.parseManufacturerData(hex(gpsFrameHex.substring(0, 40)))!!))
        assertNull(VanBeacon.decodeGpsEnv(VanBeacon.parseManufacturerData(hex(statusFrameHex))!!))
    }

    @Test
    fun decodeStatus_matchesFirmwareGoldenFrame() {
        val s = VanBeacon.decodeStatus(VanBeacon.parseManufacturerData(hex(statusFrameHex))!!)!!
        assertEquals(0x10, s.seq)
        assertEquals(1, s.fwVersion)
        assertEquals(6, s.resetCode)
        assertEquals("Task watchdog", VanBeacon.resetReasonLabel(s.resetCode))
        assertEquals(3725L, s.uptimeSeconds)
        assertEquals(42, s.bootCount)
        assertEquals(3, s.wdtResets)
        assertEquals(1, s.panicResets)
        assertEquals(7, s.brownoutResets)
        assertEquals(2, s.swResets)
        assertEquals(4, s.bleRecoveries)
        assertEquals(5, s.sensorRecoveries0)
        assertEquals(6, s.sensorRecoveries1)
        assertEquals(VanBeacon.TYPE_GPS_ENV, s.primaryType)
    }

    @Test
    fun extractFrames_keepsFramesOfOtherBoardTypes() {
        // A future board type (0x02): the scanner gives it to all pipelines, the GPS decoder rejects it.
        val frames = VanBeacon.extractFrames(hex("0201060cffffff565302070102030405"))
        assertEquals(1, frames.size)
        assertEquals(0x02, frames[0].type)
        assertFalse(VanBeacon.isKnownType(0x02))
        assertTrue(VanBeacon.isKnownType(VanBeacon.TYPE_GPS_ENV))
        assertTrue(VanBeacon.isKnownType(VanBeacon.TYPE_STATUS))
        assertNull(VanBeacon.decodeGpsEnv(frames[0]))
    }

    @Test
    fun linkState_followsPacketAndSequenceAge() {
        val p = GpsBeaconPipeline
        assertEquals(GpsBeaconPipeline.Companion.LinkState.WAITING, p.linkState(100_000L, 0L, 0L))
        assertEquals(GpsBeaconPipeline.Companion.LinkState.RECEIVING, p.linkState(100_000L, 99_000L, 98_000L))
        assertEquals(GpsBeaconPipeline.Companion.LinkState.FROZEN, p.linkState(100_000L, 99_000L, 60_000L))
        assertEquals(GpsBeaconPipeline.Companion.LinkState.LOST, p.linkState(100_000L, 60_000L, 60_000L))
    }

    @Test
    fun acceptAddress_honoursConfiguredMacAndLocksToFirstBeacon() {
        val p = GpsBeaconPipeline
        val a = "AA:BB:CC:DD:EE:01"
        val b = "AA:BB:CC:DD:EE:02"
        assertTrue(p.acceptAddress("aa:bb:cc:dd:ee:01", a, null, 0L, 0L))
        assertFalse(p.acceptAddress(a, b, null, 0L, 0L))
        // No configured MAC: the first beacon is used, a second one only after the first was lost
        assertTrue(p.acceptAddress("", a, null, 1_000L, 0L))
        assertFalse(p.acceptAddress("", b, a, 10_000L, 5_000L))
        assertTrue(p.acceptAddress("", b, a, 40_000L, 5_000L))
    }
}
