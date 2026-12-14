package net.mhu.solstation.service

import android.os.SystemClock
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import net.mhu.solstation.ble.beacon.BeaconPacket
import net.mhu.solstation.ble.beacon.VanBeacon
import net.mhu.solstation.model.AppConfig
import net.mhu.solstation.model.ConfigRepository
import net.mhu.solstation.model.ConnectionPhase
import net.mhu.solstation.model.DeviceHealth
import net.mhu.solstation.model.SolarMonitorState

/**
 * Receives the GPS/environment beacon advertisements, updates the monitor state, keeps the last known good
 * location, and writes to InfluxDB at a fixed interval.
 *
 * Each van sensor is a different ESP32 board. All boards share one scan, thus the packets also contain the
 * frames of other boards. This pipeline uses only the frames of the GPS board (type 0x01, and the status frames
 * that have this primary type), and ignores the other frames.
 *
 * A beacon that is not received for [STANDBY_AFTER_MS] is in standby: the ESP32 has power only when the
 * ignition is on. A beacon that is received but repeats the same sequence number for [FROZEN_AFTER_MS] is in
 * error: the BLE controller of the ESP32 continues to advertise, but the firmware does not update the data.
 */
internal class GpsBeaconPipeline(
    private val config: AppConfig,
    private val repo: ConfigRepository,
    private val state: MutableStateFlow<SolarMonitorState>,
    private val writeInflux: suspend (Map<String, Any?>) -> Unit
) {
    companion object {
        const val STANDBY_AFTER_MS = 30_000L
        const val FROZEN_AFTER_MS = 30_000L
        const val DATA_INFLUX_INTERVAL_MS = 15_000L
        const val STATUS_INFLUX_INTERVAL_MS = 5 * 60_000L
        const val COORDS_SAVE_INTERVAL_MS = 60_000L
        private const val TICK_MS = 5_000L
        private const val ERROR_LOG_INTERVAL_MS = 60_000L

        enum class LinkState { WAITING, RECEIVING, FROZEN, LOST }

        fun linkState(now: Long, lastPacketAt: Long, lastSeqChangeAt: Long): LinkState = when {
            lastPacketAt == 0L -> LinkState.WAITING
            now - lastPacketAt >= STANDBY_AFTER_MS -> LinkState.LOST
            now - lastSeqChangeAt >= FROZEN_AFTER_MS -> LinkState.FROZEN
            else -> LinkState.RECEIVING
        }

        /**
         * Returns true if the pipeline must use a packet from [address]. With a configured MAC, only that
         * device is used. Without one, the pipeline uses the first beacon, and changes to a different beacon
         * only after the first one was lost.
         */
        fun acceptAddress(
            configuredMac: String,
            address: String,
            lockedAddress: String?,
            now: Long,
            lastPacketAt: Long
        ): Boolean {
            val mac = configuredMac.trim()
            if (mac.isNotEmpty()) return address.equals(mac, ignoreCase = true)
            if (lockedAddress == null || lockedAddress.equals(address, ignoreCase = true)) return true
            return now - lastPacketAt >= STANDBY_AFTER_MS
        }
    }

    private val lock = Any()
    private var lockedAddress: String? = null
    private var lastPacketAt = 0L
    private var lastSeq = -1
    private var lastSeqChangeAt = 0L
    private var lastCoordsSaveAt = 0L
    private var lastBootCount: Int? = null
    private var pendingData: Map<String, Any?>? = null
    private var pendingStatus: Map<String, Any?>? = null
    private var lastDataWriteAt = 0L
    private var lastStatusWriteAt = 0L
    private var reportedState = LinkState.WAITING
    @Volatile
    private var lastErrorLogAt = 0L

    /**
     * Runs the packet handler and the watchdog until the coroutine is cancelled. The caller runs the scan.
     * This function catches all errors except cancellation, because an error that goes up to the monitor job
     * stops all other device loops.
     */
    suspend fun run(packets: Flow<BeaconPacket>) = coroutineScope {
        launch { packets.collect { p -> guarded("packet") { handlePacket(p) } } }
        while (currentCoroutineContext().isActive) {
            delay(TICK_MS)
            guarded("tick") { tick(SystemClock.elapsedRealtime()) }
        }
    }

    /**
     * For single-shot mode: waits for one GPS frame, then writes it, and also the status frame if one arrived
     * before it. [packets] does not replay packets, thus the caller must start this function before the scan
     * starts.
     */
    suspend fun pollOnce(packets: Flow<BeaconPacket>, timeoutMs: Long) {
        val received = withTimeoutOrNull(timeoutMs) {
            packets.first { p ->
                guarded("packet") { handlePacket(p) }
                synchronized(lock) { pendingData != null }
            }
        }
        if (received == null) AppLogger.info("No GPS beacon received in ${timeoutMs / 1000} s")
        val (data, status) = synchronized(lock) {
            (pendingData to pendingStatus).also {
                pendingData = null
                pendingStatus = null
            }
        }
        if (data != null) writeInflux(data)
        if (status != null) writeInflux(status)
    }

    private inline fun guarded(what: String, block: () -> Unit) {
        try {
            block()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            // Record the error at most one time each minute, because a permanent error repeats each 5 s.
            val now = SystemClock.elapsedRealtime()
            if (lastErrorLogAt == 0L || now - lastErrorLogAt >= ERROR_LOG_INTERVAL_MS) {
                lastErrorLogAt = now
                AppLogger.error("GPS beacon $what handling failed", e)
            }
        }
    }

    private fun handlePacket(p: BeaconPacket) {
        for (frame in p.frames) {
            when (frame.type) {
                VanBeacon.TYPE_GPS_ENV -> VanBeacon.decodeGpsEnv(frame)?.let { onGpsEnv(p, it) }
                VanBeacon.TYPE_STATUS -> VanBeacon.decodeStatus(frame)?.let {
                    if (it.primaryType == VanBeacon.TYPE_GPS_ENV) onStatus(p, it)
                }
                else -> Unit // A frame from a different board type
            }
        }
    }

    /** Updates the link tracking. Returns null if the packet is from a different beacon, else true for new data. */
    private fun track(p: BeaconPacket, seq: Int): Boolean? = synchronized(lock) {
        if (!acceptAddress(config.gps.macAddr, p.address, lockedAddress, p.elapsedMillis, lastPacketAt)) {
            return@synchronized null
        }
        if (lockedAddress != null && !lockedAddress.equals(p.address, ignoreCase = true)) {
            AppLogger.info("GPS beacon changed from $lockedAddress to ${p.address}")
            // The boot count and the status data are from the previous board.
            lastBootCount = null
            lastStatusWriteAt = 0L
            pendingStatus = null
        }
        lockedAddress = p.address
        // After a standby, the first packet is new data even if its sequence number is the same by chance.
        // If not, the old seq change time makes the beacon look frozen.
        if (lastPacketAt == 0L || p.elapsedMillis - lastPacketAt >= STANDBY_AFTER_MS) lastSeq = -1
        lastPacketAt = p.elapsedMillis
        // Android reports each advertisement, thus the same frame arrives some times until the next refresh.
        if (seq == lastSeq) return@synchronized false
        lastSeq = seq
        lastSeqChangeAt = p.elapsedMillis
        true
    }

    private fun deviceTags(p: BeaconPacket): Map<String, Any?> = linkedMapOf(
        "__device" to p.address,
        "__client" to "VanBeacon"
    )

    private fun onGpsEnv(p: BeaconPacket, r: VanBeacon.GpsEnvReading) {
        val isNew = track(p, r.seq) ?: return
        if (!isNew) return

        val fields = LinkedHashMap<String, Any?>()
        fields["__name"] = config.gps.name
        fields.putAll(deviceTags(p))
        fields.putAll(r.toFields())
        fields["rssi"] = p.rssi

        val lat = r.lat
        val lon = r.lon
        val hasFix = r.fix && lat != null && lon != null && (lat != 0.0 || lon != 0.0)
        val (saveCoords, firstData) = synchronized(lock) {
            pendingData = fields
            val save = hasFix && p.elapsedMillis - lastCoordsSaveAt >= COORDS_SAVE_INTERVAL_MS
            if (save) lastCoordsSaveAt = p.elapsedMillis
            val first = reportedState != LinkState.RECEIVING
            reportedState = LinkState.RECEIVING
            save to first
        }
        if (saveCoords && lat != null && lon != null) repo.saveGpsCoords(lat, lon)
        if (firstData) {
            AppLogger.info(
                "GPS beacon ${p.address} received (RSSI ${p.rssi} dBm, " +
                    (if (r.fix) "fix with ${r.satellites ?: 0} satellites" else "no fix") +
                    (if (r.envValid) ", ${r.temperatureC} °C" else ", BME680 not reporting") + ")"
            )
        }

        state.update {
            val haveCoords = hasFix || (it.currentLat != null && it.currentLon != null)
            it.copy(
                currentLat = if (hasFix) lat else it.currentLat,
                currentLon = if (hasFix) lon else it.currentLon,
                gpsSource = when {
                    hasFix -> "BLE beacon"
                    haveCoords -> "Last Known Good (beacon has no GPS fix)"
                    else -> "BLE beacon (no GPS fix)"
                },
                gpsEnvData = fields,
                gpsUpdatedAt = p.wallMillis,
                gpsRssi = p.rssi,
                gpsBeaconAddress = p.address,
                gpsHealth = DeviceHealth(
                    phase = ConnectionPhase.RECEIVING,
                    lastSuccessMillis = p.wallMillis,
                    lastAttemptMillis = p.wallMillis,
                    consecutiveFailures = 0,
                    lastError = null
                )
            )
        }
    }

    private fun onStatus(p: BeaconPacket, s: VanBeacon.DeviceStatus) {
        val isNew = track(p, s.seq) ?: return
        if (!isNew) return

        val fields = LinkedHashMap<String, Any?>()
        fields["__name"] = "${config.gps.name}_status"
        fields.putAll(deviceTags(p))
        fields.putAll(s.toFields())

        val (first, rebooted) = synchronized(lock) {
            val previous = lastBootCount
            lastBootCount = s.bootCount
            pendingStatus = fields
            val reboot = previous != null && previous != s.bootCount
            // Write a new boot at the next tick, and not only after the status interval.
            if (previous == null || reboot) lastStatusWriteAt = 0L
            (previous == null) to reboot
        }
        val reason = VanBeacon.resetReasonLabel(s.resetCode)
        if (first) {
            AppLogger.info(
                "GPS beacon status: firmware ${s.fwVersion}, boot #${s.bootCount}, last reset: $reason, " +
                    "up ${s.uptimeSeconds} s, resets wdt=${s.wdtResets} panic=${s.panicResets} " +
                    "brownout=${s.brownoutResets} sw=${s.swResets}"
            )
        } else if (rebooted) {
            val abnormal = s.resetCode in setOf(4, 5, 6, 7)
            val msg = "GPS beacon restarted (boot #${s.bootCount}, reason: $reason)"
            if (abnormal) AppLogger.warn(msg) else AppLogger.info(msg)
        }
        state.update { it.copy(gpsStatusData = fields, gpsStatusUpdatedAt = p.wallMillis) }
    }

    private suspend fun tick(now: Long) {
        val (link, changed, frozenSeq) = synchronized(lock) {
            val ls = linkState(now, lastPacketAt, lastSeqChangeAt)
            val changed = ls != reportedState
            reportedState = ls
            Triple(ls, changed, lastSeq)
        }
        if (changed) {
            when (link) {
                LinkState.LOST -> {
                    AppLogger.info("GPS beacon not received for ${STANDBY_AFTER_MS / 1000} s (ignition off?), keeping the last known location")
                    synchronized(lock) { pendingData = null }
                    state.update {
                        it.copy(
                            gpsSource = if (it.currentLat != null && it.currentLon != null) "Last Known Good" else "Standby",
                            gpsHealth = it.gpsHealth.copy(phase = ConnectionPhase.STANDBY, lastError = null)
                        )
                    }
                }
                LinkState.FROZEN -> {
                    val msg = "Beacon data frozen (sequence $frozenSeq for ${FROZEN_AFTER_MS / 1000} s): firmware not updating"
                    AppLogger.warn("GPS $msg")
                    synchronized(lock) { pendingData = null }
                    state.update {
                        it.copy(
                            gpsHealth = it.gpsHealth.copy(
                                phase = ConnectionPhase.ERROR,
                                consecutiveFailures = it.gpsHealth.consecutiveFailures + 1,
                                lastError = msg
                            )
                        )
                    }
                }
                else -> Unit
            }
        }

        val writes = ArrayList<Map<String, Any?>>(2)
        synchronized(lock) {
            val data = pendingData
            if (data != null && now - lastDataWriteAt >= DATA_INFLUX_INTERVAL_MS) {
                writes.add(data)
                pendingData = null
                lastDataWriteAt = now
            }
            val status = pendingStatus
            if (status != null && (lastStatusWriteAt == 0L || now - lastStatusWriteAt >= STATUS_INFLUX_INTERVAL_MS)) {
                writes.add(status)
                pendingStatus = null
                lastStatusWriteAt = now
            }
        }
        writes.forEach { writeInflux(it) }
    }
}
