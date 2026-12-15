package net.mhu.solstation.network

import net.mhu.solstation.model.SolarMonitorState
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

class CloudClientTest {

    private val now = 1_800_000_000_000L

    @Test
    fun buildPayload_containsRoundedValuesAndAges() {
        val state = SolarMonitorState(
            batteryData = mapOf(
                "percentage" to 87.456,
                "voltage" to 13.2549,
                "power" to -42.37,
                "temperature" to 18.25
            ),
            batteryUpdatedAt = now - 30_000L,
            chargerData = mapOf("pv_power" to 151, "alternator_power" to 0),
            chargerUpdatedAt = now - 45_000L,
            fridgeData = mapOf("temperature_0" to 3.0, "temperature_1" to null),
            fridgeUpdatedAt = now - 10_000L,
            currentLat = 47.1234567,
            currentLon = 8.7654321,
            gpsEnvData = mapOf("gps_fix" to 1),
            gpsUpdatedAt = now - 5_000L
        )

        val p = CloudClient.buildPayload(state, "van", -35.04, now)

        assertEquals("van", p["device_id"])
        assertEquals(87.5, p["bat_pct"])
        assertEquals(13.25, p["bat_v"])
        assertEquals(-42.4, p["bat_w"])
        assertEquals(-35.0, p["bat_w_avg_1h"])
        assertEquals(18.3, p["bat_temp"])
        assertEquals(30L, p["bat_age_s"])
        assertEquals(151.0, p["pv_w"])
        assertEquals(0.0, p["alt_w"])
        assertEquals(45L, p["chg_age_s"])
        assertEquals(3.0, p["fridge_temp_0"])
        assertFalse(p.containsKey("fridge_temp_1"))
        assertEquals(10L, p["fridge_age_s"])
        assertEquals(47.12346, p["lat"])
        assertEquals(8.76543, p["lon"])
        assertEquals(1, p["gps_live"])
    }

    @Test
    fun buildPayload_omitsUnknownAndNonFiniteValues() {
        val state = SolarMonitorState(batteryData = mapOf("percentage" to Double.NaN))

        val p = CloudClient.buildPayload(state, "van", null, now)

        assertEquals(mapOf<String, Any>("device_id" to "van"), p)
    }

    @Test
    fun buildPayload_lastKnownPositionIsNotLive() {
        val noFix = SolarMonitorState(
            currentLat = 47.0, currentLon = 8.0,
            gpsEnvData = mapOf("gps_fix" to 0), gpsUpdatedAt = now
        )
        val oldFix = noFix.copy(gpsEnvData = mapOf("gps_fix" to 1), gpsUpdatedAt = now - 120_000L)
        val saved = SolarMonitorState(currentLat = 47.0, currentLon = 8.0)

        assertEquals(0, CloudClient.buildPayload(noFix, "van", null, now)["gps_live"])
        assertEquals(0, CloudClient.buildPayload(oldFix, "van", null, now)["gps_live"])
        assertEquals(0, CloudClient.buildPayload(saved, "van", null, now)["gps_live"])
    }
}
