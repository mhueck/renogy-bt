package net.mhu.solstation.network

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import net.mhu.solstation.model.CloudConfig
import net.mhu.solstation.model.SolarMonitorState
import org.json.JSONObject
import java.math.BigDecimal
import java.math.RoundingMode
import java.net.HttpURLConnection
import java.net.URL

/**
 * Sends a small status record to the cloud endpoint in `cloud/` (API Gateway with an API key, Lambda,
 * DynamoDB). The record contains only the most important values. A value that is not known is not in the record.
 */
object CloudClient {

    /** A GPS frame that is older than this is not live: the van is parked, or the beacon has no power. */
    private const val GPS_LIVE_MAX_AGE_MS = 60_000L

    /**
     * Returns the fields of the status record. [batteryAvgPower1h] is the mean battery power of the last
     * hour in W (negative: discharge), or null if there is not sufficient data.
     * Each `*_age_s` field gives the age of the last correct data from a device, in seconds.
     */
    fun buildPayload(
        state: SolarMonitorState,
        deviceId: String,
        batteryAvgPower1h: Double?,
        nowMillis: Long
    ): Map<String, Any> {
        val out = LinkedHashMap<String, Any>()
        fun num(key: String, value: Any?, decimals: Int) {
            val d = (value as? Number)?.toDouble() ?: return
            if (!d.isFinite()) return
            out[key] = BigDecimal.valueOf(d).setScale(decimals, RoundingMode.HALF_UP).toDouble()
        }
        fun age(key: String, updatedAt: Long?) {
            if (updatedAt == null) return
            out[key] = ((nowMillis - updatedAt) / 1000L).coerceAtLeast(0L)
        }

        out["device_id"] = deviceId

        val bat = state.batteryData
        num("bat_pct", bat["percentage"], 1)
        num("bat_v", bat["voltage"], 2)
        num("bat_w", bat["power"], 1)
        num("bat_w_avg_1h", batteryAvgPower1h, 1)
        num("bat_temp", bat["temperature"], 1)
        age("bat_age_s", state.batteryUpdatedAt)

        val chg = state.chargerData
        num("pv_w", chg["pv_power"], 0)
        num("alt_w", chg["alternator_power"], 0)
        age("chg_age_s", state.chargerUpdatedAt)

        val frg = state.fridgeData
        num("fridge_temp_0", frg["temperature_0"], 1)
        num("fridge_temp_1", frg["temperature_1"], 1)
        age("fridge_age_s", state.fridgeUpdatedAt)

        // `currentLat` and `currentLon` keep the last known good position when the beacon has no fix.
        num("lat", state.currentLat, 5)
        num("lon", state.currentLon, 5)
        if (state.currentLat != null && state.currentLon != null) {
            val gpsAt = state.gpsUpdatedAt
            val fix = (state.gpsEnvData["gps_fix"] as? Number)?.toInt() == 1
            val live = fix && gpsAt != null && nowMillis - gpsAt <= GPS_LIVE_MAX_AGE_MS
            out["gps_live"] = if (live) 1 else 0
        }
        return out
    }

    /**
     * Sends [payload] as JSON with an HTTP POST. Throws an exception if the URL is not HTTPS, or if the
     * server does not return HTTP 2xx.
     */
    suspend fun push(config: CloudConfig, payload: Map<String, Any>) = withContext(Dispatchers.IO) {
        val url = URL(config.url.trim())
        // CAUTION: Do not remove this guard. The manifest lets the app use cleartext HTTP, and HTTP sends
        // the API key without encryption.
        if (url.protocol != "https") throw Exception("Cloud URL must start with https://")
        val body = JSONObject(payload).toString().toByteArray(Charsets.UTF_8)

        val conn = (url.openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 10_000
            readTimeout = 10_000
            doOutput = true
            // CAUTION: Do not follow redirects. A redirect sends the `x-api-key` header to a different host.
            instanceFollowRedirects = false
            setFixedLengthStreamingMode(body.size)
            setRequestProperty("Content-Type", "application/json")
            setRequestProperty("x-api-key", config.apiKey.trim())
        }
        try {
            conn.outputStream.use { it.write(body) }
            val code = conn.responseCode
            if (code !in 200..299) {
                val errBody = try {
                    conn.errorStream?.bufferedReader()?.use { it.readText().take(200) } ?: ""
                } catch (_: Exception) {
                    ""
                }
                throw Exception("Cloud HTTP $code: $errBody")
            }
        } finally {
            conn.disconnect()
        }
    }
}
