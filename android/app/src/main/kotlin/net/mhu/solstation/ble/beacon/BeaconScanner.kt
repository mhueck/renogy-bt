package net.mhu.solstation.ble.beacon

import android.annotation.SuppressLint
import android.bluetooth.BluetoothManager
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.SystemClock
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withTimeoutOrNull
import net.mhu.solstation.service.AppLogger
import java.util.concurrent.ConcurrentHashMap
import kotlin.math.max
import kotlin.math.min

/** One advertisement from a van sensor beacon. */
class BeaconPacket(
    val address: String,
    val rssi: Int,
    val frames: List<VanBeacon.Frame>,
    /** SystemClock.elapsedRealtime() at reception, for time spans */
    val elapsedMillis: Long,
    /** System.currentTimeMillis() at reception, for display and InfluxDB */
    val wallMillis: Long
)

/**
 * A continuous BLE scan for van sensor beacons, with a hardware-offloadable filter on the manufacturer data.
 * Android continues filtered scans when the screen is off.
 *
 * One scan receives all van sensor boards. The service runs one instance, and each pipeline collects [packets]
 * and uses only the frames of its board type.
 *
 * The scan restarts itself:
 *  - every 20 minutes, because Android changes scans older than 30 minutes to opportunistic mode;
 *  - after 2 minutes without a beacon, because Android silently ignores a start when the app started more
 *    than 5 scans in 30 seconds, and a stopped scan looks the same as a parked van;
 *  - after onScanFailed, and when [requestRestart] is called (for example after Bluetooth turns on).
 *
 * Android permits 5 scan starts for each app in 30 seconds, and the sensor clients also start scans. Thus a
 * scan that cannot start or that fails waits with an exponential backoff (5 s to 60 s, 30 s minimum after
 * SCAN_FAILED_SCANNING_TOO_FREQUENTLY). The backoff resets after the scan runs [HEALTHY_AFTER_MS] or receives
 * a beacon. The log shows an error one time, until it changes or the scan runs again.
 */
@SuppressLint("MissingPermission")
class BeaconScanner(private val context: Context) {
    companion object {
        private const val RESTART_PERIOD_MS = 20 * 60_000L
        private const val SILENCE_RESTART_MS = 2 * 60_000L
        private const val MIN_START_GAP_MS = 7_000L
        private const val TICK_MS = 5_000L
        private const val BACKOFF_MIN_MS = 5_000L
        private const val BACKOFF_MAX_MS = 60_000L
        private const val TOO_FREQUENT_WAIT_MS = 30_000L
        private const val HEALTHY_AFTER_MS = 30_000L
        // ScanCallback.SCAN_FAILED_SCANNING_TOO_FREQUENTLY. The constant is public only from API 33.
        private const val SCAN_FAILED_TOO_FREQUENTLY = 6
    }

    /** A restart request. [failureCode] is the onScanFailed error code, or null for a planned restart. */
    private class Restart(val reason: String, val failureCode: Int? = null)

    private val _packets = MutableSharedFlow<BeaconPacket>(
        extraBufferCapacity = 64,
        onBufferOverflow = BufferOverflow.DROP_OLDEST
    )
    val packets: SharedFlow<BeaconPacket> = _packets.asSharedFlow()

    private val restartRequests = Channel<Restart>(Channel.CONFLATED)

    @Volatile
    private var lastPacketElapsed = 0L

    private val unknownTypesLogged = ConcurrentHashMap.newKeySet<Int>()

    // Only the coroutine in run() reads and writes these fields.
    private var activeScanner: BluetoothLeScanner? = null
    private var failures = 0
    private var reportedError: String? = null

    private val callback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            handle(result)
        }

        override fun onBatchScanResults(results: MutableList<ScanResult>) {
            results.forEach { handle(it) }
        }

        override fun onScanFailed(errorCode: Int) {
            restartRequests.trySend(Restart("scan failed (error $errorCode)", errorCode))
        }
    }

    private fun handle(result: ScanResult) {
        val frames = VanBeacon.extractFrames(result.scanRecord?.bytes)
        if (frames.isEmpty()) return
        for (f in frames) {
            if (!VanBeacon.isKnownType(f.type) && unknownTypesLogged.add(f.type)) {
                AppLogger.info(
                    "Beacon ${result.device.address} sends frame type 0x%02X, which this app version cannot decode"
                        .format(f.type)
                )
            }
        }
        val now = SystemClock.elapsedRealtime()
        lastPacketElapsed = now
        _packets.tryEmit(
            BeaconPacket(
                address = result.device.address,
                rssi = result.rssi,
                frames = frames,
                elapsedMillis = now,
                wallMillis = System.currentTimeMillis()
            )
        )
    }

    fun requestRestart(reason: String) {
        restartRequests.trySend(Restart(reason))
    }

    /** Scans until the coroutine is cancelled. */
    suspend fun run() {
        failures = 0
        reportedError = null
        var lastStart = 0L
        var started = false
        try {
            while (currentCoroutineContext().isActive) {
                val gap = lastStart + MIN_START_GAP_MS - SystemClock.elapsedRealtime()
                if (lastStart != 0L && gap > 0) delay(gap)

                lastStart = SystemClock.elapsedRealtime()
                var error: String? = null
                var tooFrequent = false
                try {
                    error = startScan()
                    if (error == null) {
                        if (!started) {
                            AppLogger.info("Beacon scan started")
                            started = true
                        }
                        val restart = supervise(lastStart)
                        stopScan()
                        if (restart.failureCode == null) {
                            AppLogger.debug("Restarting beacon scan: ${restart.reason}")
                            continue
                        }
                        error = restart.reason
                        tooFrequent = restart.failureCode == SCAN_FAILED_TOO_FREQUENTLY
                    }
                } catch (e: CancellationException) {
                    throw e
                } catch (e: Exception) {
                    // An error that goes up to the monitor job stops all other device loops.
                    stopScan()
                    error = "unexpected error: ${e.message ?: e.javaClass.simpleName}"
                }

                failures++
                val waitMs = backoffMs(failures, tooFrequent)
                if (error != reportedError) {
                    AppLogger.warn("Beacon scan not running: $error (retry in ${waitMs / 1000} s)")
                    reportedError = error
                } else {
                    AppLogger.debug("Beacon scan not running: $error (retry in ${waitMs / 1000} s)")
                }
                // A Bluetooth-on event ends the wait early.
                withTimeoutOrNull(waitMs) { restartRequests.receive() }
            }
        } finally {
            stopScan()
        }
    }

    private fun backoffMs(failures: Int, tooFrequent: Boolean): Long {
        val ms = min(BACKOFF_MIN_MS shl min(failures - 1, 4), BACKOFF_MAX_MS) // 5, 10, 20, 40, 60 s
        return if (tooFrequent) max(ms, TOO_FREQUENT_WAIT_MS) else ms
    }

    private fun markHealthy() {
        if (failures == 0) return
        failures = 0
        if (reportedError != null) {
            AppLogger.info("Beacon scan running again")
            reportedError = null
        }
    }

    private suspend fun supervise(startedAt: Long): Restart {
        while (true) {
            val request = withTimeoutOrNull(TICK_MS) { restartRequests.receive() }
            if (request != null) return request
            val now = SystemClock.elapsedRealtime()
            if (now - startedAt >= HEALTHY_AFTER_MS || lastPacketElapsed > startedAt) markHealthy()
            if (now - startedAt >= RESTART_PERIOD_MS) return Restart("periodic restart")
            val lastSeen = max(lastPacketElapsed, startedAt)
            if (now - lastSeen >= SILENCE_RESTART_MS) return Restart("no beacon for ${(now - lastSeen) / 1000} s")
        }
    }

    private fun startScan(): String? {
        val adapter = (context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager)?.adapter
            ?: return "no Bluetooth adapter"
        if (!adapter.isEnabled) return "Bluetooth is off"
        val scanner = adapter.bluetoothLeScanner ?: return "LE scanner not available"
        val filter = ScanFilter.Builder()
            .setManufacturerData(VanBeacon.COMPANY_ID, VanBeacon.FILTER_DATA, VanBeacon.FILTER_MASK)
            .build()
        val settings = ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_BALANCED)
            .setCallbackType(ScanSettings.CALLBACK_TYPE_ALL_MATCHES)
            .setReportDelay(0L)
            .build()
        return try {
            scanner.startScan(listOf(filter), settings, callback)
            activeScanner = scanner
            null
        } catch (e: Exception) {
            e.message ?: e.javaClass.simpleName
        }
    }

    private fun stopScan() {
        val scanner = activeScanner ?: return
        activeScanner = null
        try {
            scanner.stopScan(callback)
        } catch (_: Exception) {
            // Bluetooth is off: the stack has already stopped the scan.
        }
    }
}
