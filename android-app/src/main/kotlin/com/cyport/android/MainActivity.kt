package com.cyport.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.provider.Settings
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Launcher. Five tabs:
 *   GAME     — start, picture (render size, widescreen, FPS limit), shader cache;
 *   GRAPHICS — Vulkan driver, GPU Turbo, frame generation (LSFG), a note on the in-game graphics presets;
 *   SYSTEM   — file access, game folder (its logs/ subfolder holds the logs) and the game file check, in-game HUD /
 *              on-screen controller, about;
 *   DEBUG    — everything that exists for diagnosing a run (time-limited run, debug logs, Turnip / ir3 flags), behind
 *              one switch: off = the game starts as if none of it was set;
 *   LOGS     — the last log.
 * The interface is English by default; the EN / RU switch in the top bar changes it (L10n) and rebuilds the activity.
 */
class MainActivity : Activity() {
    companion object {
        internal const val REQ_MANAGE_STORAGE = 1001
        internal const val REQ_PICK_TREE = 1002
        internal const val REQ_EXPORT_LOG = 1003
        internal const val REQ_PICK_DRIVER = 1004
        internal const val REQ_PICK_LSFG = 1005
        // "_v2": the tab order changed in 0.1.98 (an old index would open another page).
        private const val KEY_UI_TAB = "ui_tab_v2"

        private val TABS: List<Pair<String, String>>
            get() = listOf("▶" to tr("GAME", "ИГРА"), "◈" to tr("GRAPHICS", "ГРАФИКА"), "⚙" to tr("SYSTEM", "СИСТЕМА"),
                "⚒" to tr("DEBUG", "ОТЛАДКА"), "≡" to tr("LOGS", "ЛОГИ"))
        private const val TAB_PLAY = 0
        private const val TAB_GFX = 1
        private const val TAB_SYSTEM = 2
        private const val TAB_DEBUG = 3
        private const val TAB_LOGS = 4

        /** RAM the kernel manages, MiB (/proc/meminfo MemTotal: a little under the advertised size), 0 = unreadable. */
        internal val DEVICE_RAM_MB: Int by lazy {
            try {
                File("/proc/meminfo").useLines { lines ->
                    lines.first { it.startsWith("MemTotal:") }.split(Regex("\\s+"))[1].toLong() / 1024
                }.toInt()
            } catch (_: Exception) {
                0
            }
        }

        /**
         * "Memory the game sees" choices, MiB (0 = the device's real RAM). Only sizes below the phone's own RAM: an
         * 8 GB phone (~7.4 GiB managed) is not offered "8 GB", which would be more than it has.
         */
        internal val GAME_RAM_OPTIONS_MB: List<Int>
            get() = listOf(0) + listOf(8192, 6144, 4096).filter { DEVICE_RAM_MB == 0 || it < DEVICE_RAM_MB }
        internal val GAME_RAM_LABELS: List<String>
            get() = GAME_RAM_OPTIONS_MB.map { if (it == 0) tr("AUTO", "АВТО") else tr("${it / 1024} GB", "${it / 1024} ГБ") }
    }

    internal lateinit var ui: CyberFactory

    // Persistent state (SharedPreferences: only the launcher writes these)
    internal var renderHeight = GameActivity.DEFAULT_RENDER_HEIGHT
    internal var alarmSec = 0
    internal var driverId = DriverStore.SYSTEM_ID
    internal val tuFlags = mutableSetOf<String>()
    internal var tuAutotune = ""
    internal var ir3Debug = ""
    internal var debugMode = false
    internal var debugLog = false
    internal var shaderDebug = false
    internal var gpuBreadcrumbs = false
    internal var perfDiag = true
    private var psoWarmup = true
    internal var abFlags = 0  // CyPortJni.AB_*: old code paths for A/B runs (debug mode only)
    /** Memory the game is told the machine has, MiB; 0 = the device's real RAM. */
    internal var gameRamMb = 0

    // Values the in-game panel changes too (a file both processes read; reloaded on every resume).
    internal var live = LiveSettings()
    internal var widescreen: Boolean
        get() = live.widescreen
        set(v) { live.widescreen = v }

    // Views
    private val pages = mutableListOf<View>()
    private val navItems = mutableListOf<LinearLayout>()
    private lateinit var playStatusBox: LinearLayout
    internal lateinit var resolutionBtn: Button
    internal lateinit var tuAutotuneBtn: Button
    internal lateinit var ir3DebugBtn: Button
    internal lateinit var driversBox: LinearLayout
    internal lateinit var tuDebugValue: TextView
    internal lateinit var tuDebugExtra: EditText
    internal val tuChecks = mutableMapOf<String, android.widget.CheckBox>()
    internal lateinit var turboSelect: (Int) -> Unit
    internal lateinit var lsfgStatusText: TextView
    internal lateinit var debugBody: LinearLayout
    internal lateinit var permStatusText: TextView
    internal lateinit var permButton: Button
    internal lateinit var pathEdit: EditText
    internal lateinit var gameStatusText: TextView
    private lateinit var startButton: Button
    // Above the start button: why the game cannot start (red), tap = details.
    private lateinit var startBlockBox: LinearLayout
    // The game file check (GameFiles): the last result, the folder it was for, a counter that drops stale results.
    private var filesCheck: GameFiles.Result? = null
    private var filesCheckRoot: String? = null
    private var filesCheckGen = 0
    private var filesCheckRunning = false
    internal lateinit var logMetaText: TextView
    internal lateinit var logPreviewText: TextView
    // Setters of the controls that mirror LiveSettings (the game may have changed the values meanwhile).
    internal val liveSync = ArrayList<() -> Unit>()

    internal var selectedLogFile: File? = null
    internal val isLsfgStatusReady: Boolean get() = ::lsfgStatusText.isInitialized
    internal val isTuDebugViewReady: Boolean get() = ::tuDebugExtra.isInitialized
    internal val isLogViewReady: Boolean get() = ::logMetaText.isInitialized

    internal fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()
    internal fun prefs() = getSharedPreferences(LogStorage.PREFS_NAME, MODE_PRIVATE)
    internal fun dataDir(): File = File(filesDir, "cp2077_data")

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        L10n.load(this)
        ui = CyberFactory(this)
        window.statusBarColor = Cyber.BG
        window.navigationBarColor = Cyber.BLACK
        loadPrefs()

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Cyber.BG)
        }
        root.addView(buildTopBar())

        val pageHost = FrameLayout(this)
        listOf(buildPlayPage(), buildGraphicsPage(), buildSystemPage(), buildDebugPage(), buildLogsPage()).forEach { content ->
            val scroll = ScrollView(this).apply {
                isFillViewport = true
                isVerticalScrollBarEnabled = false
                addView(content)
            }
            pages += scroll
            pageHost.addView(scroll, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        }
        root.addView(pageHost, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
        val nav = buildNavBar()
        root.addView(nav)
        // targetSdk 35 draws edge-to-edge: keep the header below the status bar and the tabs above the
        // gesture bar (the nav background still extends under it).
        root.setOnApplyWindowInsetsListener { v, insets ->
            val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
            v.setPadding(bars.left, bars.top, bars.right, 0)
            nav.setPadding(dp(6), 0, dp(6), dp(6) + bars.bottom)
            insets
        }
        setContentView(root)
        selectTab(prefs().getInt(KEY_UI_TAB, TAB_PLAY).coerceIn(0, TABS.size - 1))
    }

    override fun onResume() {
        super.onResume()
        // The in-game panel may have changed these while the launcher was in the background.
        live = LiveSettings.load(this)
        liveSync.forEach { it() }
        // Files may have been copied or removed meanwhile: check the game folder again (the old result shows until then).
        checkGameFiles(force = true)
        refreshStatus()
        refreshDrivers()
        refreshLsfg()
        loadLatestOrSelectedLog(forceLatest = true)
    }

    override fun onPause() {
        super.onPause()
        savePrefs()
    }

    // ---------------------------------------------------------------- prefs

    private fun loadPrefs() {
        val p = prefs()
        live = LiveSettings.load(this)
        renderHeight = GameActivity.resolutionForHeight(
            p.getInt(LogStorage.KEY_RENDER_HEIGHT, GameActivity.DEFAULT_RENDER_HEIGHT),
        ).third
        alarmSec = when (p.getInt(LogStorage.KEY_ALARM_SEC, 0)) { 30 -> 30; 15 -> 15; else -> 0 }
        driverId = p.getString(LogStorage.KEY_VK_DRIVER, DriverStore.SYSTEM_ID) ?: DriverStore.SYSTEM_ID
        tuFlags.clear()
        tuFlags += TuDebugFlags.parse(p.getString(LogStorage.KEY_TU_DEBUG, "") ?: "")
        tuAutotune = (p.getString(LogStorage.KEY_TU_AUTOTUNE, "") ?: "")
            .let { v -> if (TuDebugFlags.AUTOTUNE_ALGOS.any { it.name == v }) v else "" }
        ir3Debug = (p.getString(LogStorage.KEY_IR3_DEBUG, "") ?: "")
            .let { v -> if (TuDebugFlags.IR3_DEBUG_OPTIONS.any { it.name == v }) v else "" }
        debugLog = p.getBoolean(LogStorage.KEY_DEBUG_LOG, false)
        shaderDebug = p.getBoolean(LogStorage.KEY_SHADER_DEBUG, false)
        perfDiag = p.getBoolean(LogStorage.KEY_PERF_DIAG, true)
        gpuBreadcrumbs = p.getBoolean(LogStorage.KEY_GPU_BREADCRUMBS, false)
        psoWarmup = p.getBoolean(LogStorage.KEY_PSO_WARMUP, true)
        abFlags = p.getInt(LogStorage.KEY_AB_FLAGS, 0).let { f ->
            // A CPU count above this phone's cores (settings carried over from another phone) falls back to "System".
            val count = (f and CyPortJni.EXP_CPU_COUNT_MASK) ushr CyPortJni.EXP_CPU_COUNT_SHIFT
            if (count > LiveSettings.CPU_COUNT) f and CyPortJni.EXP_CPU_COUNT_MASK.inv() else f
        }
        gameRamMb = p.getInt(LogStorage.KEY_GAME_RAM_MB, 0).let { if (it in GAME_RAM_OPTIONS_MB) it else 0 }
        // First start of a build with the debug switch: an installation that already has saved settings keeps
        // behaving exactly as before (its diagnostics, flags and run limit stay applied); a fresh one starts clean.
        debugMode = if (p.contains(LogStorage.KEY_DEBUG_MODE)) p.getBoolean(LogStorage.KEY_DEBUG_MODE, false)
        else p.contains(LogStorage.KEY_PERF_DIAG) || p.contains(LogStorage.KEY_TU_DEBUG)
    }

    /** Back to the built-in layout for one scheme of on-screen controls (the editor itself lives in the game). */
    internal fun resetControlLayout(scheme: String) {
        val layout = ControlLayout.load(this)
        if (!layout.hasChanges(scheme)) {
            Toast.makeText(this, tr("This layout is already the built-in one", "Эта раскладка и так стандартная"), Toast.LENGTH_SHORT).show()
            return
        }
        layout.resetScheme(scheme)
        layout.save(this)
        Toast.makeText(this, tr("Layout reset", "Раскладка сброшена"), Toast.LENGTH_SHORT).show()
    }

    internal fun savePrefs() {
        if (!::pathEdit.isInitialized || !::tuDebugExtra.isInitialized) return
        prefs().edit()
            .putString(LogStorage.KEY_GAME_ROOT, pathEdit.text.toString().trim())
            .remove(LogStorage.KEY_LOG_DIR)
            .putInt(LogStorage.KEY_ALARM_SEC, alarmSec)
            .putBoolean(LogStorage.KEY_DEBUG_MODE, debugMode)
            .putBoolean(LogStorage.KEY_DEBUG_LOG, debugLog)
            .putBoolean(LogStorage.KEY_SHADER_DEBUG, shaderDebug)
            .putInt(LogStorage.KEY_RENDER_HEIGHT, renderHeight)
            .putString(LogStorage.KEY_VK_DRIVER, driverId)
            .putBoolean(LogStorage.KEY_PERF_DIAG, perfDiag)
            .putBoolean(LogStorage.KEY_GPU_BREADCRUMBS, gpuBreadcrumbs)
            .putBoolean(LogStorage.KEY_PSO_WARMUP, psoWarmup)
            .putInt(LogStorage.KEY_AB_FLAGS, abFlags)
            .putInt(LogStorage.KEY_GAME_RAM_MB, gameRamMb)
            .putString(LogStorage.KEY_TU_DEBUG, TuDebugFlags.ALL.map { it.name }.filter { it in tuFlags }.joinToString(","))
            .putString(LogStorage.KEY_TU_DEBUG_EXTRA, tuDebugExtra.text.toString().trim())
            .putString(LogStorage.KEY_TU_AUTOTUNE, tuAutotune)
            .putString(LogStorage.KEY_IR3_DEBUG, ir3Debug)
            .apply()
        live.save(this)
    }

    internal fun tuDebugString(): String = TuDebugFlags.join(tuFlags, tuDebugExtra.text.toString())

    internal fun autotuneButtonLabel(): String = "TU_AUTOTUNE_ALGO: ${TuDebugFlags.autotuneLabel(tuAutotune)}"

    internal fun chooseAutotuneDialog() {
        val algos = TuDebugFlags.AUTOTUNE_ALGOS
        val items = algos.map { (if (it.name.isEmpty()) "default" else it.name) + " — " + it.hint }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("TU_AUTOTUNE_ALGO")
            .setSingleChoiceItems(items, algos.indexOfFirst { it.name == tuAutotune }) { dlg, which ->
                tuAutotune = algos[which].name
                tuAutotuneBtn.text = autotuneButtonLabel()
                savePrefs()
                refreshStatus()
                dlg.dismiss()
            }
            .setNegativeButton(tr("Cancel", "Отмена"), null)
            .show()
    }

    internal fun ir3DebugButtonLabel(): String = "IR3_SHADER_DEBUG: ${TuDebugFlags.ir3DebugLabel(ir3Debug)}"

    internal fun chooseIr3DebugDialog() {
        val opts = TuDebugFlags.IR3_DEBUG_OPTIONS
        val items = opts.map { (if (it.name.isEmpty()) tr("not set", "не задано") else it.name) + " — " + it.hint }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("IR3_SHADER_DEBUG")
            .setSingleChoiceItems(items, opts.indexOfFirst { it.name == ir3Debug }) { dlg, which ->
                ir3Debug = opts[which].name
                ir3DebugBtn.text = ir3DebugButtonLabel()
                savePrefs()
                refreshStatus()
                dlg.dismiss()
            }
            .setNegativeButton(tr("Cancel", "Отмена"), null)
            .show()
    }

    // ---------------------------------------------------------------- chrome

    private fun buildTopBar(): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(18), dp(18), dp(18), dp(10))
        val brand = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.BOTTOM
            addView(TextView(this@MainActivity).apply {
                text = "CYPORT"
                setTextColor(Cyber.YELLOW)
                textSize = 26f
                typeface = Cyber.SANS_COND
                letterSpacing = 0.06f
                // Chromatic offset: a cyan ghost of the logo slightly to the left.
                setShadowLayer(0.01f, -dp(2).toFloat(), 0f, Cyber.CYAN)
            })
            addView(TextView(this@MainActivity).apply {
                text = "  // CP2077"
                setTextColor(Cyber.RED)
                textSize = 14f
                typeface = Cyber.MONO_BOLD
                setPadding(0, 0, 0, dp(4))
            })
            // Interface language: the active one is lit; tapping the other saves the settings and rebuilds the
            // activity in that language (the game process reads the choice at its next start).
            addView(View(this@MainActivity), LinearLayout.LayoutParams(0, 1, 1f))
            listOf(false to "EN", true to "RU").forEach { (ru, code) ->
                addView(TextView(this@MainActivity).apply {
                    text = code
                    textSize = 12f
                    typeface = Cyber.MONO_BOLD
                    letterSpacing = 0.06f
                    setTextColor(if (L10n.russian == ru) Cyber.YELLOW else Cyber.MUTED)
                    setPadding(dp(8), dp(6), dp(8), dp(6))
                    contentDescription = if (ru) "Русский" else "English"
                    setOnClickListener {
                        if (L10n.russian != ru) {
                            savePrefs()
                            L10n.setRussian(this@MainActivity, ru)
                            recreate()
                        }
                    }
                })
            }
        }
        addView(brand)
        addView(TextView(this@MainActivity).apply {
            text = "${Build.MANUFACTURER} ${Build.MODEL} · ${SocNames.brand()} · ANDROID ${Build.VERSION.RELEASE} · v${appVersion()}".uppercase()
            setTextColor(Cyber.MUTED)
            textSize = 10f
            typeface = Cyber.MONO
            letterSpacing = 0.05f
            setPadding(0, dp(2), 0, dp(10))
        })
        // Neon rule with a "glitch" segment.
        addView(LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(View(this@MainActivity).apply { setBackgroundColor(Cyber.YELLOW) },
                LinearLayout.LayoutParams(dp(56), dp(3)))
            addView(View(this@MainActivity).apply { setBackgroundColor(Cyber.CYAN) },
                LinearLayout.LayoutParams(dp(14), dp(3)).apply { leftMargin = dp(4) })
            addView(View(this@MainActivity).apply { setBackgroundColor(Cyber.LINE) },
                LinearLayout.LayoutParams(0, dp(1), 1f).apply { leftMargin = dp(4); topMargin = dp(1) })
        })
    }

    private fun buildNavBar(): View = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        setBackgroundColor(Cyber.BLACK)
        setPadding(dp(6), 0, dp(6), dp(6))
        TABS.forEachIndexed { i, (glyph, label) ->
            val item = LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(0, 0, 0, dp(6))
                addView(View(this@MainActivity), LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(2)))
                addView(TextView(this@MainActivity).apply {
                    text = glyph
                    textSize = 17f
                    gravity = Gravity.CENTER
                    setPadding(0, dp(7), 0, 0)
                })
                addView(TextView(this@MainActivity).apply {
                    text = label
                    textSize = 9f
                    typeface = Cyber.MONO_BOLD
                    letterSpacing = 0.06f
                    gravity = Gravity.CENTER
                    maxLines = 1
                })
                setOnClickListener { selectTab(i) }
            }
            navItems += item
            addView(item, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        }
    }

    private fun selectTab(index: Int) {
        pages.forEachIndexed { i, v -> v.visibility = if (i == index) View.VISIBLE else View.GONE }
        navItems.forEachIndexed { i, item ->
            val on = i == index
            item.getChildAt(0).setBackgroundColor(if (on) Cyber.YELLOW else 0)
            (item.getChildAt(1) as TextView).setTextColor(if (on) Cyber.YELLOW else Cyber.DIM)
            (item.getChildAt(2) as TextView).setTextColor(if (on) Cyber.YELLOW else Cyber.MUTED)
        }
        prefs().edit().putInt(KEY_UI_TAB, index).apply()
        if (index == TAB_LOGS) loadLatestOrSelectedLog(forceLatest = false)
    }

    internal fun pageColumn(): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(14), dp(12), dp(14), dp(20))
    }

    // ---------------------------------------------------------------- page: play

    private fun buildPlayPage(): View {
        val col = pageColumn()

        val hero = ui.panel(Cyber.YELLOW)
        hero.addView(ui.header("01", tr("Launch", "Запуск"), "NC-2077 // MACOS ARM64"))
        hero.addView(TextView(this).apply {
            text = "CYBERPUNK 2077"
            setTextColor(Cyber.TEXT)
            textSize = 28f
            typeface = Cyber.SANS_COND
            letterSpacing = 0.04f
            setShadowLayer(0.01f, dp(2).toFloat(), 0f, 0x88FF003C.toInt())
        })
        playStatusBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(8), 0, dp(4))
        }
        hero.addView(playStatusBox)
        startBlockBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = CutCornerDrawable(0x33FF003C, Cyber.RED, dp(1).toFloat(), dp(10).toFloat())
            setPadding(dp(12), dp(10), dp(12), dp(10))
            visibility = View.GONE
        }
        hero.addView(startBlockBox, ui.full(View(this), 10))
        startButton = ui.primary(tr("Start", "Запустить")) { launchGame() }
        hero.addView(startButton, ui.full(View(this), 12))
        col.addView(hero, ui.panelLp())

        val pic = ui.panel(Cyber.CYAN)
        pic.addView(ui.header("02", tr("Picture", "Картинка"), "RENDER"))
        pic.addView(ui.label(tr("Render resolution", "Разрешение рендера"), top = 0))
        resolutionBtn = ui.ghost(resolutionLabel(), Cyber.YELLOW) { chooseResolutionDialog() }
        pic.addView(resolutionBtn, ui.full(View(this), 0))
        val (wideRow, wideSw) = ui.toggle(
            tr("Widescreen", "Широкий экран"),
            tr("The game renders in the phone screen's proportions instead of 16:9: the picture fills the whole " +
                "width with no black bars (a really wider view, not a stretch). More pixels: at the same height " +
                "the GPU load is higher. Also switchable in the game.",
                "Игра рендерит в пропорциях экрана телефона, а не 16:9: картинка на всю ширину, без чёрных полос " +
                "(настоящий более широкий обзор, не растяжение). Пикселей больше — при той же высоте нагрузка на GPU " +
                "выше. Переключается и в игре."),
            widescreen,
        ) {
            widescreen = it
            resolutionBtn.text = resolutionLabel()
            savePrefs()
            refreshStatus()
        }
        pic.addView(wideRow)
        liveSync += {
            if (wideSw.isChecked != live.widescreen) wideSw.isChecked = live.widescreen
            resolutionBtn.text = resolutionLabel()
        }
        val (fpsBox, fpsBar) = ui.slider(tr("FPS limit", "Лимит FPS"), LiveSettings.FPS_SLIDER_OFF, LiveSettings.FPS_LIMIT_MAX,
            LiveSettings.fpsToSlider(live.fpsLimit), { LiveSettings.fpsSliderText(it) },
            onChange = { live.fpsLimit = LiveSettings.fpsFromSlider(it) },
            onDone = { live.save(this); refreshStatus() },
            step = LiveSettings.FPS_STEP,
        )
        pic.addView(fpsBox)
        pic.addView(ui.body(tr("An even game frame pace. With frame generation (GRAPHICS tab), set the limit slightly below what " +
            "the game holds steadily.",
            "Ровный темп кадров игры. С генерацией кадров (вкладка «Графика») ставьте лимит чуть ниже " +
            "того, что игра держит стабильно."), Cyber.DIM, 11f))
        liveSync += {
            syncBar(fpsBar, ui.sliderProgress(LiveSettings.fpsToSlider(live.fpsLimit), LiveSettings.FPS_SLIDER_OFF,
                LiveSettings.FPS_LIMIT_MAX, LiveSettings.FPS_STEP))
        }
        col.addView(pic, ui.panelLp())

        val pso = ui.panel(Cyber.YELLOW)
        pso.addView(ui.header("03", tr("Shaders", "Шейдеры"), "PSO"))
        pso.addView(ui.toggle(
            tr("PSO warm-up at start", "Прогрев PSO при запуске"),
            tr("Recorded PSOs that are still missing are compiled first: fewer hitches in the game.",
                "Сначала докомпилируются недостающие записанные PSO — меньше фризов в игре."),
            psoWarmup,
        ) { psoWarmup = it; savePrefs() }.first)
        pso.addView(ui.row(
            ui.ghost(tr("Compile now", "Скомпилировать сейчас")) { launchGame(psoWarmupOnly = true) },
            ui.ghost(tr("Clear cache", "Очистить кэш"), Cyber.RED) { clearCacheDialog() },
        ))
        col.addView(pso, ui.panelLp())
        return col
    }

    // ---------------------------------------------------------------- page: graphics

    // ---- frame generation (LSFG) ----
    // ---- drivers ----

    // ---------------------------------------------------------------- page: system

    // ---------------------------------------------------------------- page: debug

    // ---------------------------------------------------------------- page: logs

    // ---------------------------------------------------------------- status

    internal fun refreshStatus() {
        if (!::pathEdit.isInitialized || !::playStatusBox.isInitialized || !::tuDebugExtra.isInitialized) return
        val hasAllFiles = Environment.isExternalStorageManager()
        permStatusText.text = if (hasAllFiles) tr("All-files access: granted", "Доступ ко всем файлам: выдан") else
            tr("All-files access is not granted: it is needed to read the game and write logs.",
                "Доступ ко всем файлам не выдан — он нужен для чтения игры и записи логов.")
        permStatusText.setTextColor(if (hasAllFiles) Cyber.GREEN else Cyber.RED)
        permButton.visibility = if (hasAllFiles) View.GONE else View.VISIBLE

        val rootPath = pathEdit.text.toString().trim()
        val root = File(rootPath)
        val exe = File(root, GameFiles.EXE)
        val exeOk = exe.isFile && exe.canRead()
        // The file check of this folder: started here when there is none yet (onResume and Check redo it).
        val files = filesCheck?.takeIf { filesCheckRoot == rootPath }
        if (hasAllFiles && exeOk && files == null && !filesCheckRunning) checkGameFiles()
        val exeStatus = when {
            !root.exists() -> tr("Folder not found: ${root.absolutePath}", "Папка не найдена: ${root.absolutePath}")
            !exe.exists() -> tr("Binary not found: ${exe.absolutePath}", "Бинарник не найден: ${exe.absolutePath}")
            !exe.canRead() -> tr("No read permission: ${exe.absolutePath}", "Нет прав чтения: ${exe.absolutePath}")
            else -> tr("Binary OK: ${exe.length() / (1024 * 1024)} MiB", "Бинарник OK: ${exe.length() / (1024 * 1024)} MiB")
        }
        val filesStatus = when {
            !exeOk -> null
            files == null -> tr("Game files: checking…", "Файлы игры: проверка…")
            files.ok -> tr("Game files: OK (${files.checkedFiles})", "Файлы игры: OK (${files.checkedFiles})")
            else -> tr("Game files: ${filesSummary(files)} — CHECK shows the list",
                "Файлы игры: ${filesSummary(files)} — «Проверить» покажет список")
        }
        gameStatusText.text = listOfNotNull(exeStatus, filesStatus,
            tr("Log folder: ${logsDir().absolutePath}", "Папка логов: ${logsDir().absolutePath}")).joinToString("\n")
        gameStatusText.setTextColor(if (!exeOk || (files != null && !files.ok)) Cyber.YELLOW else Cyber.GREEN)

        // Above the start button: why the game cannot start; the button stays tappable and says the same.
        val blocker = startBlocker(rootPath, files)
        startBlockBox.removeAllViews()
        startBlockBox.visibility = if (blocker != null) View.VISIBLE else View.GONE
        startButton.alpha = if (blocker != null) 0.4f else 1f
        if (blocker != null) {
            startBlockBox.addView(ui.body(tr("CANNOT START: ", "ЗАПУСК НЕВОЗМОЖЕН: ") + blocker.title, Cyber.RED, 12.5f).apply {
                typeface = Cyber.MONO_BOLD
                setPadding(0, 0, 0, 0)
            })
            startBlockBox.addView(ui.body(blocker.detail, Cyber.TEXT, 11.5f))
            startBlockBox.addView(ui.body(blocker.hint, Cyber.YELLOW, 11f).apply { typeface = Cyber.MONO })
            startBlockBox.setOnClickListener { blocker.action() }
        }

        // The start panel: what the next launch will use.
        val driver = DriverStore.find(this, driverId)
        playStatusBox.removeAllViews()
        if (blocker == null && exeOk) {
            val filesStat = when {
                files == null -> ui.stat(tr("Game files", "Файлы игры"), tr("checking…", "проверка…"), Cyber.MUTED)
                !files.ep1Installed -> ui.stat(tr("Game files", "Файлы игры"), tr("OK · no Phantom Liberty", "OK · без Phantom Liberty"), Cyber.YELLOW)
                else -> ui.stat(tr("Game files", "Файлы игры"), "OK", Cyber.GREEN)
            }
            if (files != null) filesStat.setOnClickListener { showFilesReport(files) }
            playStatusBox.addView(filesStat)
        }
        playStatusBox.addView(ui.stat(tr("Render", "Рендер"), resolutionLabel(), Cyber.TEXT))
        playStatusBox.addView(ui.stat(tr("Driver", "Драйвер"), driver?.name ?: tr("System", "Системный"), if (driver != null) Cyber.CYAN else Cyber.TEXT))
        if (live.frameGen != 0) {
            // LSFG needs the player's Lossless.dll.
            val ok = lsfgDll().exists()
            playStatusBox.addView(ui.stat(tr("Frame generation", "Генерация кадров"),
                if (ok) "LSFG x${live.frameGen}" else tr("no Lossless.dll", "нет Lossless.dll"),
                if (ok) Cyber.CYAN else Cyber.YELLOW))
        }
        if (live.fpsLimit != 0) playStatusBox.addView(ui.stat(tr("FPS limit", "Лимит FPS"), "${live.fpsLimit}", Cyber.CYAN))
        if (gameRamMb != 0) playStatusBox.addView(ui.stat(tr("Memory for the game", "Память для игры"), tr("${gameRamMb / 1024} GB", "${gameRamMb / 1024} ГБ"), Cyber.YELLOW))
        if (live.cpuMask != 0L) playStatusBox.addView(ui.stat(tr("CPU cores", "Ядра CPU"), live.cpuSummary(), Cyber.YELLOW))
        if (live.gpuTurbo != LiveSettings.TURBO_OFF) {
            playStatusBox.addView(ui.stat("GPU Turbo", LiveSettings.turboLabel(live.gpuTurbo), Cyber.YELLOW))
        }
        val dbg = debugSummary(driver)
        if (dbg.isNotEmpty()) {
            playStatusBox.addView(ui.body(tr("DEBUG: $dbg", "ОТЛАДКА: $dbg"), Cyber.YELLOW, 10.5f).apply { typeface = Cyber.MONO })
        }
    }

    // ---------------------------------------------------------------- game file check

    /** Why a start is impossible: [title] after "CANNOT START:", [detail], [hint] = what a tap does. */
    private class Blocker(val title: String, val detail: String, val hint: String, val action: () -> Unit)

    /** The first reason a normal start cannot work, or null. [files] = the file check of [rootPath], if done. */
    private fun startBlocker(rootPath: String, files: GameFiles.Result?): Blocker? {
        val root = File(rootPath)
        val exe = File(root, GameFiles.EXE)
        val toSystem = tr("Tap: SYSTEM tab", "Нажмите — вкладка «Система»")
        return when {
            !Environment.isExternalStorageManager() -> Blocker(tr("no file access", "нет доступа к файлам"),
                tr("All-files access is needed to read the game and write logs.",
                    "Доступ ко всем файлам нужен, чтобы читать игру и писать логи."),
                toSystem) { selectTab(TAB_SYSTEM) }
            !root.isDirectory -> Blocker(tr("game folder not found", "папка игры не найдена"),
                tr("$rootPath does not exist. Choose the folder that holds Cyberpunk2077.app.",
                    "$rootPath не существует. Выберите папку, в которой лежит Cyberpunk2077.app."),
                toSystem) { selectTab(TAB_SYSTEM) }
            !exe.isFile -> Blocker(tr("no game in this folder", "в этой папке нет игры"),
                tr("$rootPath has no ${GameFiles.EXE}. Choose the folder that holds Cyberpunk2077.app.",
                    "В $rootPath нет ${GameFiles.EXE}. Выберите папку, в которой лежит Cyberpunk2077.app."),
                toSystem) { selectTab(TAB_SYSTEM) }
            !exe.canRead() -> Blocker(tr("the game cannot be read", "игру нельзя прочитать"),
                tr("No read permission: ${exe.absolutePath}", "Нет прав чтения: ${exe.absolutePath}"),
                toSystem) { selectTab(TAB_SYSTEM) }
            files != null && !files.ok -> Blocker(
                if (GameFiles.anotherVersion(files)) tr("another game version", "другая версия игры")
                else tr("game files missing or damaged", "не хватает файлов игры или они повреждены"),
                filesSummary(files) + tr(". The game would stop right after the start.",
                    ". Игра остановится сразу после запуска."),
                tr("Tap: the list of files", "Нажмите — список файлов")) { showFilesReport(files) }
            else -> null
        }
    }

    private fun filesSummary(r: GameFiles.Result): String = listOfNotNull(
        r.missingCount.takeIf { it > 0 }?.let { tr("$it missing", "не хватает: $it") },
        r.wrongSizeCount.takeIf { it > 0 }?.let { tr("$it with a wrong size", "неверный размер: $it") },
    ).joinToString(", ")

    /**
     * Checks the game folder off the UI thread (about 90 stat calls) and refreshes the status; [then] gets the result
     * on the UI thread. Without [force], a result for the same folder is reused. A newer check drops an older one.
     */
    internal fun checkGameFiles(force: Boolean = false, then: ((GameFiles.Result) -> Unit)? = null) {
        if (!::pathEdit.isInitialized) return
        val rootPath = pathEdit.text.toString().trim()
        val cached = filesCheck
        if (!force && cached != null && filesCheckRoot == rootPath) { then?.invoke(cached); return }
        val gen = ++filesCheckGen
        filesCheckRunning = true
        Thread {
            val r = GameFiles.check(applicationContext, File(rootPath))
            runOnUiThread {
                if (isFinishing || isDestroyed || gen != filesCheckGen) return@runOnUiThread
                filesCheckRunning = false
                filesCheck = r
                filesCheckRoot = rootPath
                refreshStatus()
                then?.invoke(r)
            }
        }.start()
    }

    /** The check's details: what is missing, what has a wrong size, what to do; the list can be copied. */
    internal fun showFilesReport(r: GameFiles.Result) {
        if (isFinishing) return
        val text = GameFiles.report(r)
        val body = TextView(this).apply {
            this.text = text
            textSize = 11.5f  // the dialog theme's text colour (the other launcher dialogs use it too)
            typeface = Cyber.MONO
            setTextIsSelectable(true)
            setPadding(dp(20), dp(10), dp(20), dp(10))
        }
        val title = when {
            r.ok -> tr("Game files: OK", "Файлы игры: OK")
            else -> tr("The game cannot start: ${filesSummary(r)}", "Игра не запустится: ${filesSummary(r)}")
        }
        AlertDialog.Builder(this)
            .setTitle(title)
            .setView(ScrollView(this).apply { addView(body) })
            .setPositiveButton("OK", null)
            .setNeutralButton(tr("Copy", "Скопировать")) { _, _ ->
                val cm = getSystemService(CLIPBOARD_SERVICE) as ClipboardManager
                cm.setPrimaryClip(ClipData.newPlainText("CyPort-Android game files", text))
                Toast.makeText(this, tr("Copied", "Скопировано"), Toast.LENGTH_SHORT).show()
            }
            .show()
    }

    // ---------------------------------------------------------------- launch

    private fun launchGame(psoWarmupOnly: Boolean = false, freshCheck: Boolean = false) {
        savePrefs()
        val gameRoot = pathEdit.text.toString().trim()
        val exe = File(gameRoot, GameFiles.EXE)
        if (!psoWarmupOnly) {
            // A game with missing or cut-short files stops itself within a second; say what is wrong instead. The
            // files are checked again right before every start (about 90 stat calls): a result from before files were
            // moved in a file manager must not let a start through (the re-check on return runs in the background
            // and the old result stood until it ended).
            val files = if (freshCheck) filesCheck?.takeIf { filesCheckRoot == gameRoot } else null
            if (freshCheck && files == null) return  // the folder field changed meanwhile: the user starts again
            val blocker = startBlocker(gameRoot, files)
            if (blocker != null) {
                if (files == null || files.ok) {
                    Toast.makeText(this, tr("Cannot start: ", "Запуск невозможен: ") + blocker.title, Toast.LENGTH_LONG).show()
                }
                blocker.action()
                return
            }
            if (files == null) {
                // Check now (a fraction of a second), then start or show the list.
                checkGameFiles(force = true) { launchGame(freshCheck = true) }
                return
            }
        }
        if (!Environment.isExternalStorageManager()) {
            Toast.makeText(this, tr("Grant all-files access first (SYSTEM tab)", "Сначала выдайте доступ ко всем файлам (вкладка «Система»)"), Toast.LENGTH_LONG).show()
            selectTab(TAB_SYSTEM)
            return
        }
        if (!exe.exists() || !exe.canRead()) {
            Toast.makeText(this, tr("Game file unavailable: ${exe.absolutePath}", "Файл игры недоступен: ${exe.absolutePath}"), Toast.LENGTH_LONG).show()
            selectTab(TAB_SYSTEM)
            return
        }
        val driver = DriverStore.find(this, driverId)
        val mesa = driver != null && driver.isMesa
        // The debug tab's switch: off = none of its values reach the game.
        val dbg = debugMode

        val dir = logsDir().apply { mkdirs() }
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val logFile = File(dir, "cyport_${stamp}.log")
        val dataDir = dataDir().apply { mkdirs() }

        prefs().edit().putString(LogStorage.KEY_LAST_LOG, logFile.absolutePath).apply()
        selectedLogFile = logFile

        val intent = Intent(this, GameActivity::class.java).apply {
            putExtra(GameActivity.EXTRA_GAME_ROOT, gameRoot)
            putExtra(GameActivity.EXTRA_DATA_DIR, dataDir.absolutePath)
            putExtra(GameActivity.EXTRA_LOG_PATH, logFile.absolutePath)
            putExtra(GameActivity.EXTRA_ALARM_SEC, if (dbg) alarmSec else 0)
            putExtra(GameActivity.EXTRA_DEBUG_LOG, dbg && debugLog)
            putExtra(GameActivity.EXTRA_SHADER_DEBUG, dbg && shaderDebug)
            putExtra(GameActivity.EXTRA_PSO_WARMUP_ONLY, psoWarmupOnly)
            val (_, w, h) = GameActivity.resolutionForHeight(renderHeight)
            putExtra(GameActivity.EXTRA_RENDER_WIDTH, w)
            putExtra(GameActivity.EXTRA_RENDER_HEIGHT, h)
            putExtra(GameActivity.EXTRA_VK_DRIVER_DIR, driver?.dir?.absolutePath ?: "")
            putExtra(GameActivity.EXTRA_VK_DRIVER_LIB, driver?.libraryName ?: "")
            putExtra(GameActivity.EXTRA_TU_DEBUG, if (dbg) tuDebugString() else "")
            putExtra(GameActivity.EXTRA_TU_AUTOTUNE, if (dbg && mesa) tuAutotune else "")
            putExtra(GameActivity.EXTRA_IR3_DEBUG, if (dbg && mesa) ir3Debug else "")
            putExtra(GameActivity.EXTRA_GPU_TURBO, live.gpuTurbo)
            putExtra(GameActivity.EXTRA_PSO_WARMUP, psoWarmup)
            putExtra(GameActivity.EXTRA_PERF_DIAG, dbg && perfDiag)
            putExtra(GameActivity.EXTRA_GPU_BREADCRUMBS, dbg && gpuBreadcrumbs)
            putExtra(GameActivity.EXTRA_AB_FLAGS, if (dbg) abFlags else 0)
            putExtra(GameActivity.EXTRA_LSFG_DLL, lsfgDll().takeIf { it.exists() }?.absolutePath ?: "")
            putExtra(GameActivity.EXTRA_GAME_RAM_MB, gameRamMb)
            putExtra(GameActivity.EXTRA_FILES_CHECK,
                filesCheck?.takeIf { filesCheckRoot == gameRoot }?.let { GameFiles.logLine(it) } ?: "")
        }
        startActivity(intent)
    }

    // ---------------------------------------------------------------- shader cache

    /** Runtime shader cache: v<N>/ (SPIR-V + VkPipelineCache), pso_library/, hot_pipelines.txt. */
    internal fun shaderCacheDir(): File = File(dataDir(), "shader_cache")

    private fun dirSize(f: File): Long = f.walkTopDown().filter { it.isFile }.sumOf { it.length() }

    private fun clearCacheDialog() {
        val root = shaderCacheDir()
        Thread {
            // Thousands of SPIR-V files: sizes are summed off the UI thread.
            val pso = File(root, "pso_library")
            val total = if (root.exists()) dirSize(root) else 0L
            val psoSize = if (pso.exists()) dirSize(pso) else 0L
            val mib = { b: Long -> "${b / (1024 * 1024)} MiB" }
            val items = arrayOf(
                tr("Compiled cache (${mib(total - psoSize)}): the PSO library stays, the warm-up rebuilds it",
                    "Скомпилированный кэш (${mib(total - psoSize)}) — библиотека PSO остаётся, прогрев пересоберёт его"),
                tr("Everything, including the PSO library (${mib(total)}): shaders are recorded again in the game",
                    "Всё, включая библиотеку PSO (${mib(total)}) — шейдеры заново записываются в игре"),
            )
            runOnUiThread {
                if (isFinishing) return@runOnUiThread
                AlertDialog.Builder(this)
                    .setTitle(tr("Clear the shader cache? (the game must be closed)", "Очистить кэш шейдеров? (игра должна быть закрыта)"))
                    .setItems(items) { _, which -> clearShaderCache(keepPsoLibrary = which == 0) }
                    .setNegativeButton(tr("Cancel", "Отмена"), null)
                    .show()
            }
        }.start()
    }

    private fun clearShaderCache(keepPsoLibrary: Boolean) {
        val root = shaderCacheDir()
        Thread {
            // The light option keeps the PSO library (recorded states) and hot_pipelines.txt (the next run's
            // ir3 dump list): both are inputs, not compiled output.
            val ok = if (!root.exists()) true
            else if (keepPsoLibrary) {
                root.listFiles()?.filter { it.name != "pso_library" && it.name != "hot_pipelines.txt" }
                    ?.all { it.deleteRecursively() } ?: true
            } else root.deleteRecursively()
            runOnUiThread {
                Toast.makeText(this, if (ok) tr("Shader cache cleared", "Кэш шейдеров очищен") else tr("Some cache files could not be deleted", "Часть файлов кэша не удалось удалить"),
                    Toast.LENGTH_SHORT).show()
                refreshStatus()
            }
        }.start()
    }

    // ---------------------------------------------------------------- activity results

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val uri = data?.data
        if (resultCode != RESULT_OK || uri == null) return
        when (requestCode) {
            REQ_PICK_TREE -> {
                val resolved = treeUriToFilesystemPath(uri)
                if (resolved != null) {
                    pathEdit.setText(resolved)
                    savePrefs()
                    refreshStatus()
                } else {
                    Toast.makeText(this, tr("Could not convert the URI; enter the path by hand", "Не удалось преобразовать URI, введите путь вручную"), Toast.LENGTH_LONG).show()
                }
            }
            REQ_EXPORT_LOG -> {
                val src = selectedLogFile
                if (src != null && src.exists()) {
                    contentResolver.openOutputStream(uri)?.use { out -> src.inputStream().use { it.copyTo(out) } }
                    Toast.makeText(this, tr("Log saved: ${src.name}", "Лог сохранён: ${src.name}"), Toast.LENGTH_SHORT).show()
                }
            }
            REQ_PICK_DRIVER -> installDriver(uri)
            REQ_PICK_LSFG -> installLsfgDll(uri)
        }
    }

    // ---------------------------------------------------------------- logs

    private fun treeUriToFilesystemPath(uri: Uri): String? {
        val docId = DocumentsContract.getTreeDocumentId(uri) ?: return null
        return when {
            docId.startsWith("primary:") -> "/storage/emulated/0/" + docId.removePrefix("primary:")
            docId.startsWith("raw:") -> docId.removePrefix("raw:")
            else -> null
        }
    }

    internal fun appVersion(): String =
        runCatching { packageManager.getPackageInfo(packageName, 0).versionName }.getOrNull() ?: "?"
}
