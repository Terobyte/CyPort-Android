package com.cyport.android

import android.os.Handler
import android.util.Log
import java.io.File
import java.util.Locale

/**
 * Overrides read from the marker folder /sdcard/cyport-android (the app's private files cannot be edited over adb: the
 * package is not debuggable). An absent file changes nothing.
 *  - cyport_fg.txt: `off` | `x2` | `x3`, optionally followed by `flow=25|50|75|100` and `perf=0|1` (frame generation;
 *    flow / perf left out = the launcher's values). Polled while the game runs; deleted = the launcher's values again.
 *  - cyport_adpf.txt: `0` | `1` | `2` (ADPF off / on / eco). Polled the same way.
 *  - cyport_render_height: an integer (render height), read once at start; it wins over the launcher's choice.
 */
object SdcardOverrides {
    private const val TAG = "CyPort"
    private const val DIR = "/sdcard/cyport-android"
    val FG_FILE = File(DIR, "cyport_fg.txt")
    val ADPF_FILE = File(DIR, "cyport_adpf.txt")
    private val RENDER_HEIGHT_FILE = File(DIR, "cyport_render_height")

    // Last content handed over (null = file absent), process-wide: a recreated activity keeps comparing against it.
    @Volatile var fgSeen: String? = null
    @Volatile var adpfSeen: String? = null

    /** flow / performance null = keep the launcher's value. */
    data class FrameGen(val multiplier: Int, val flow: Int?, val performance: Boolean?)

    /** Trimmed content; null when the file is absent or unreadable. */
    fun read(f: File): String? = try {
        if (f.isFile) f.readText().trim() else null
    } catch (_: Exception) {
        null
    }

    fun parseFrameGen(text: String): FrameGen? {
        val parts = text.lowercase(Locale.ROOT).split(Regex("[\\s,;]+")).filter { it.isNotEmpty() }
        if (parts.isEmpty()) return null
        val mult = when (parts[0]) {
            "off", "x0", "0" -> 0
            "x2", "2" -> 2
            "x3", "3" -> 3
            else -> return null
        }
        var flow: Int? = null
        var perf: Boolean? = null
        for (p in parts.drop(1)) {
            val kv = p.split('=', limit = 2)
            if (kv.size != 2) return null
            when (kv[0]) {
                "flow" -> flow = kv[1].toIntOrNull()?.takeIf { it in LiveSettings.FG_FLOW_VALUES } ?: return null
                "perf" -> perf = when (kv[1]) { "0" -> false; "1" -> true; else -> return null }
                else -> return null
            }
        }
        return FrameGen(mult, flow, perf)
    }

    fun parseAdpf(text: String): Int? =
        text.toIntOrNull()?.takeIf { it in LiveSettings.ADPF_OFF..LiveSettings.ADPF_EFFICIENT }

    fun renderHeight(): Int? = read(RENDER_HEIGHT_FILE)?.toIntOrNull()

    /** logcat and the game log. */
    fun log(line: String) {
        Log.i(TAG, line)
        CyPortJni.nativeLogLine(line)
    }

    /**
     * Stats cyport_fg.txt and cyport_adpf.txt once a second on its own thread (a file is read only when its mtime or
     * size changed) and posts each content change (null = deleted) to [handler]'s thread. [stop] ends it.
     */
    class Poller(
        private val handler: Handler,
        private val onFg: (String?) -> Unit,
        private val onAdpf: (String?) -> Unit,
    ) {
        @Volatile private var stopped = false
        private val thread = Thread({ loop() }, "CyPortOverrides").apply { isDaemon = true }

        fun start() = thread.start()

        fun stop() {
            stopped = true
            thread.interrupt()
        }

        private class Stamp(var mtime: Long = -1L, var size: Long = -1L)

        private fun loop() {
            val fgStamp = Stamp()
            val adpfStamp = Stamp()
            while (!stopped) {
                check(FG_FILE, fgStamp, { fgSeen }, { fgSeen = it }, onFg)
                check(ADPF_FILE, adpfStamp, { adpfSeen }, { adpfSeen = it }, onAdpf)
                try {
                    Thread.sleep(1000L)
                } catch (_: InterruptedException) {
                    return
                }
            }
        }

        private fun check(f: File, stamp: Stamp, seen: () -> String?, setSeen: (String?) -> Unit, cb: (String?) -> Unit) {
            val mtime = f.lastModified()  // 0 when absent
            val size = if (mtime == 0L) -1L else f.length()
            if (mtime == stamp.mtime && size == stamp.size) return
            stamp.mtime = mtime
            stamp.size = size
            val text = if (mtime == 0L) null else read(f)
            if (text == seen()) return
            setSeen(text)
            handler.post { if (!stopped) cb(text) }
        }
    }
}
