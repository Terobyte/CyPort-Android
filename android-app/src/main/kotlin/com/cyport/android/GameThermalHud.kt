package com.cyport.android

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.PowerManager
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import java.io.File
import java.util.Locale

/**
 * Ownership of the thermal HUD: CPU / GPU sensor zones, the coloured temperature line and the
 * thermal-status / battery log lines. The context is only used inside the scan / refresh methods
 * (never in the constructor), qualified exactly as the activity used it.
 */
internal class GameThermalHud(private val context: Context, private val onFirstScan: () -> Unit) {
    private var cpuTempZones: List<File>? = null  // thermal_zone*/temp of CPU / GPU sensors, found on first use
    private var gpuTempZones: List<File>? = null
    // CPU / GPU / battery temperatures, coloured by how hot each is; shown after the FPS (full HUD modes).
    var tempsText: CharSequence = ""
        private set
    private var lastThermalStatus = -1  // PowerManager.currentThermalStatus last written to the log
    private var lastBatteryKey = ""     // battery band / charging / power saver last written to the log

    companion object {
        /**
         * Parts of thermal zone names that mark a zone which is not a temperature reading: stepped throttling levels,
         * cooling devices, limits-management and hotplug / isolation zones, trip set points, virtual (skin-model)
         * zones. Matched against the lower-case zone type.
         */
        private val NOT_A_SENSOR = listOf("step", "cdev", "cooling", "lmh", "limit", "hotplug", "isolat", "trip", "throttl", "virt")
    }

    /**
     * Finds the readable CPU / GPU sensors under /sys/class/thermal (empty when SELinux denies the reads) and writes
     * what it found to the log once.
     *
     * Besides the real sensors, vendors expose zones with "cpu" / "gpu" in the name that are not readings: stepped
     * throttling levels, cooling devices, limits and set points (friend's log 2026-12-02, Motorola edge 70 max / SM8845:
     * "CPU 105.0 C" at start with the GPU at 32 C, the battery at 21 C and thermal status none - the hottest "cpu" zone
     * was one of those). They are left out by name, and by value at start: a chip sensor far above the other sensors of
     * its kind, or one that would be throttling hard while the phone is cool, holds something else. A real sensor that
     * heats up later keeps being read; the check only runs once, when the HUD starts.
     */
    private fun findTempZones() {
        class Zone(val type: String, val file: File, val c: Double)
        val cpu = ArrayList<Zone>()
        val gpu = ArrayList<Zone>()
        val left = ArrayList<String>()
        val fmt = { c: Double -> String.format(Locale.US, "%.1f", c) }
        try {
            File("/sys/class/thermal").listFiles()?.sortedBy { it.name.removePrefix("thermal_zone").toIntOrNull() ?: 0 }
                ?.forEach { zone ->
                    if (!zone.name.startsWith("thermal_zone")) return@forEach
                    val type = try { File(zone, "type").readText().trim().lowercase(Locale.US) } catch (_: Exception) { return@forEach }
                    val temp = File(zone, "temp")
                    val c = readTempC(temp) ?: return@forEach
                    // Sensor names differ by SoC vendor: Qualcomm cpu-0-0-0 / cpuss-0 / gpuss-0, MediaTek mtktscpu /
                    // cpu-big-core0 / soc_max / gpu1, Samsung Exynos and Google Tensor BIG / MID / LITTLE / G3D.
                    val list = when {
                        type.contains("cpu") || type == "big" || type == "mid" || type == "little" -> cpu
                        type.contains("gpu") || type == "g3d" -> gpu
                        else -> return@forEach
                    }
                    if (NOT_A_SENSOR.any { type.contains(it) }) {
                        left.add("${type} ${fmt(c)} (name: not a sensor)")
                        return@forEach
                    }
                    list.add(Zone(type, temp, c))
                }
        } catch (_: Exception) {
        }
        val battTenths = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            ?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE) ?: Int.MIN_VALUE
        val batt = if (battTenths != Int.MIN_VALUE) battTenths / 10.0 else null
        val cool = (context.getSystemService(Context.POWER_SERVICE) as PowerManager).currentThermalStatus <=
            PowerManager.THERMAL_STATUS_LIGHT
        // At start the sensors of one kind sit close together (cores under load differ by ~10-20 C): one far above
        // the middle of the others is not a reading. With too few sensors to compare, a chip sensor at a level where
        // it would be throttling hard while the phone is cool and the battery cold is not one either.
        fun plausible(list: ArrayList<Zone>): List<File> {
            val median = list.map { it.c }.sorted().let { if (it.isEmpty()) 0.0 else it[it.size / 2] }
            return list.filter { z ->
                val why = when {
                    list.size >= 3 && z.c > median + 25.0 -> "far above the other sensors of its kind (middle ${fmt(median)})"
                    cool && z.c >= 95.0 && batt != null && batt < 40.0 && z.c > batt + 55.0 ->
                        "too hot for a cool phone (battery ${fmt(batt)})"
                    else -> null
                }
                if (why != null) left.add("${z.type} ${fmt(z.c)} ($why)")
                why == null
            }.map { it.file }
        }
        val cpuFiles = plausible(cpu)
        val gpuFiles = plausible(gpu).toMutableList()
        val kgsl = File("/sys/class/kgsl/kgsl-3d0/temp")
        val kgslC = if (gpuFiles.isEmpty()) readTempC(kgsl) else null
        if (kgslC != null) gpuFiles.add(kgsl)
        cpuTempZones = cpuFiles
        gpuTempZones = gpuFiles
        fun names(list: ArrayList<Zone>, kept: List<File>) =
            list.filter { kept.contains(it.file) }.joinToString(", ") { "${it.type} ${fmt(it.c)}" }.ifEmpty { "none" }
        CyPortJni.nativeLogLine(
            "Temperature sensors: CPU = max of ${cpuFiles.size} (${names(cpu, cpuFiles)}) | GPU = max of ${gpuFiles.size} (" +
                (if (kgslC != null) "kgsl-3d0 ${fmt(kgslC)}" else names(gpu, gpuFiles)) + ")" +
                (if (left.isNotEmpty()) " | left out: ${left.joinToString(", ")}" else ""),
        )
    }

    /** Sensor value in degrees C (sysfs reports millidegrees on Qualcomm, degrees on some sensors). */
    private fun readTempC(f: File): Double? = try {
        val raw = f.readText().trim().toLong()
        val c = if (raw > 1000 || raw < -1000) raw / 1000.0 else raw.toDouble()
        if (c > -40.0 && c < 150.0) c else null
    } catch (_: Exception) {
        null
    }

    private fun maxTempC(zones: List<File>?): Double? = zones?.mapNotNull { readTempC(it) }?.maxOrNull()

    /**
     * Colour of a temperature: green, yellow, orange, red. Chip sensors (CPU / GPU) by where Snapdragon parts start
     * and keep throttling (~85-95 °C); the battery by Android's own limits for charging and warnings (~40-45 °C).
     */
    private fun tempColor(c: Double, battery: Boolean): Int {
        val (warm, hot, crit) = if (battery) Triple(38.0, 42.0, 45.0) else Triple(70.0, 85.0, 95.0)
        return when {
            c >= crit -> 0xFFFF4A5A.toInt()
            c >= hot -> 0xFFFF9F1C.toInt()
            c >= warm -> 0xFFFCEE0A.toInt()
            else -> 0xFF9CFF57.toInt()
        }
    }

    /**
     * CPU / GPU / battery temperatures for the FPS line, each in its own colour. The system thermal status is not
     * shown; it goes to the log when it changes.
     */
    fun updateTemps() {
        if (cpuTempZones == null) {
            findTempZones()
            onFirstScan()
        }
        val battery = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val battTenths = battery?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE) ?: Int.MIN_VALUE
        val cpu = maxTempC(cpuTempZones)
        val gpu = maxTempC(gpuTempZones)
        val batt = if (battTenths != Int.MIN_VALUE) battTenths / 10.0 else null
        val sb = SpannableStringBuilder()
        fun add(label: String, c: Double?, isBattery: Boolean) {
            sb.append(if (sb.isEmpty()) "  " else " ").append(label).append(' ')
            if (c == null) {
                sb.append("—")
                return
            }
            val start = sb.length
            sb.append(String.format(Locale.US, "%.0f°", c))
            sb.setSpan(ForegroundColorSpan(tempColor(c, isBattery)), start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        add("CPU", cpu, false)
        add("GPU", gpu, false)
        add(tr("BAT", "АКБ"), batt, true)
        // Battery charge: on a nearly empty battery the phone's battery limiter lowers GPU / CPU clocks with no thermal
        // status at all (log 20261201_160858: 2 %, every shader 20-25 % slower than an hour before on a hotter phone).
        val level = battery?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = battery?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val pct = if (level >= 0 && scale > 0) level * 100 / scale else -1
        val plugged = (battery?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        val pm = context.getSystemService(Context.POWER_SERVICE) as PowerManager
        val saver = pm.isPowerSaveMode
        if (pct in 0..15 && !plugged) {
            val start = sb.length
            sb.append(" $pct%")
            sb.setSpan(ForegroundColorSpan(0xFFFF4A5A.toInt()), start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        tempsText = sb
        val batteryKey = "${when { pct < 0 -> -1; pct <= 5 -> 5; pct <= 10 -> 10; pct <= 15 -> 15; pct <= 20 -> 20; else -> 100 }}" +
            "/$plugged/$saver"
        if (batteryKey != lastBatteryKey) {
            CyPortJni.nativeLogLine(
                "Battery: ${if (pct >= 0) "$pct %" else "?"}, ${if (plugged) "charging" else "not charging"}, power " +
                    "saver ${if (saver) "ON" else "off"}" +
                    if (pct in 0..15 && !plugged) " - LOW: the phone may lower GPU / CPU clocks to protect the battery " +
                        "(fps drops with no thermal status)" else "",
            )
            lastBatteryKey = batteryKey
        }
        val status = pm.currentThermalStatus
        if (status != lastThermalStatus) {
            val name = when (status) {
                PowerManager.THERMAL_STATUS_NONE -> "none"
                PowerManager.THERMAL_STATUS_LIGHT -> "light"
                PowerManager.THERMAL_STATUS_MODERATE -> "moderate"
                PowerManager.THERMAL_STATUS_SEVERE -> "severe"
                PowerManager.THERMAL_STATUS_CRITICAL -> "critical"
                PowerManager.THERMAL_STATUS_EMERGENCY -> "emergency"
                else -> "shutdown"
            }
            val f = { c: Double? -> if (c != null) String.format(Locale.US, "%.1f", c) else "-" }
            CyPortJni.nativeLogLine(
                "Thermal status ${if (lastThermalStatus < 0) "at start" else "changed"}: $name " +
                    "(CPU ${f(cpu)} C, GPU ${f(gpu)} C, battery ${f(batt)} C)",
            )
            lastThermalStatus = status
        }
    }
}
