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

internal fun MainActivity.buildSystemPage(): View {
        val col = pageColumn()
        val p = prefs()

        val access = ui.panel(Cyber.RED)
        access.addView(ui.header("01", tr("File access", "Доступ к файлам"), "STORAGE"))
        permStatusText = ui.body("", Cyber.TEXT, 12.5f)
        access.addView(permStatusText)
        permButton = ui.ghost(tr("Grant all-files access", "Выдать доступ ко всем файлам"), Cyber.YELLOW) {
            startActivityForResult(
                Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:$packageName")),
                MainActivity.REQ_MANAGE_STORAGE,
            )
        }
        access.addView(permButton, ui.full(View(this), 10))
        col.addView(access, ui.panelLp())

        val game = ui.panel(Cyber.YELLOW)
        game.addView(ui.header("02", tr("Files", "Файлы"), "PATHS"))
        game.addView(ui.label(tr("Game folder (contains Cyberpunk2077.app)", "Папка игры (содержит Cyberpunk2077.app)"), top = 0))
        pathEdit = ui.input(p.getString(LogStorage.KEY_GAME_ROOT, LogStorage.DEFAULT_GAME_ROOT) ?: "")
        game.addView(pathEdit)
        game.addView(ui.row(
            ui.ghost(tr("Choose folder", "Выбрать папку")) { startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), MainActivity.REQ_PICK_TREE) },
            ui.ghost(tr("Check", "Проверить"), Cyber.YELLOW) {
                // Every game file, with the list of what is missing.
                savePrefs()
                refreshStatus()
                checkGameFiles(force = true) { showFilesReport(it) }
            },
        ))
        gameStatusText = TextView(this).apply {
            textSize = 11f
            typeface = Cyber.MONO
            setPadding(0, dp(10), 0, 0)
        }
        game.addView(gameStatusText)
        game.addView(ui.body(tr("Logs are written to the game folder, subfolder logs.",
            "Логи пишутся в папку игры, подпапка logs."), Cyber.MUTED, 11f))
        col.addView(game, ui.panelLp())

        val ingame = ui.panel(Cyber.CYAN)
        ingame.addView(ui.header("03", tr("In game", "В игре"), "HUD / PAD"))
        ingame.addView(ui.label(tr("HUD over the game", "HUD поверх игры"), top = 0))
        val (hud, setHud) = ui.segmented(LiveSettings.HUD_LABELS, live.hudMode) { i ->
            live.hudMode = i
            live.save(this)
        }
        ingame.addView(hud)
        ingame.addView(ui.body(tr("FPS (default): one line; FULL: also temperatures (coloured by heat) and CPU / GPU / RAM load; " +
                "+ LOG: the last lines of the log.",
                "FPS (по умолчанию) — одна строка; Полный — ещё температуры (цвет по нагреву) и нагрузка CPU / GPU / " +
                "ОЗУ; + Лог — последние строки лога."),
            Cyber.DIM, 11f))
        ingame.addView(ui.divider())
        val (padRow, padSw) = ui.toggle(tr("Touch controls", "Сенсорное управление"),
            tr("On-screen gamepad. A USB / Bluetooth controller is picked up automatically and hides the " +
                "on-screen one.",
                "Экранный геймпад. Контроллер по USB / Bluetooth подхватывается сам и скрывает экранный."),
            live.padEnabled) { live.padEnabled = it; live.save(this) }
        ingame.addView(padRow)
        ingame.addView(ui.label(tr("Control scheme", "Схема управления"), top = 4))
        val (schemeSeg, setScheme) = ui.segmented(LiveSettings.SCHEME_LABELS, live.controlScheme) { i ->
            live.controlScheme = i
            live.save(this)
        }
        ingame.addView(schemeSeg)
        ingame.addView(ui.body(tr("GAMEPAD: a virtual Xbox controller. TOUCH: touches act as the game's mouse and keyboard " +
            "(stick = WASD, a free swipe = look, buttons = keys; in menus a tap clicks, two fingers scroll). The buttons " +
            "follow the game's default PC key bindings. Move and resize the buttons of either scheme in the game: gear → " +
            "Edit layout.",
            "ГЕЙМПАД — виртуальный контроллер Xbox. КАСАНИЯ — касания работают как мышь и клавиатура игры (стик = WASD, " +
            "свободный свайп = обзор, кнопки = клавиши; в меню касание = щелчок, два пальца = прокрутка). Кнопки " +
            "соответствуют стандартным клавишам ПК-версии. Положение и размер кнопок обеих схем меняются в игре: " +
            "шестерёнка → «Изменить раскладку»."), Cyber.DIM, 11f))
        val (sens, sensBar) = ui.slider(tr("Look sensitivity (touch)", "Чувствительность обзора (касания)"),
            LiveSettings.LOOK_SENS_MIN, LiveSettings.LOOK_SENS_MAX, live.lookSens, { "$it %" },
            onChange = { live.lookSens = it },
            onDone = { live.save(this) },
            step = 10,
        )
        ingame.addView(sens)
        ingame.addView(ui.row(
            ui.ghost(tr("Reset gamepad layout", "Сбросить раскладку геймпада"), Cyber.RED) {
                resetControlLayout(ControlLayout.SCHEME_PAD)
            },
            ui.ghost(tr("Reset touch layout", "Сбросить раскладку касаний"), Cyber.RED) {
                resetControlLayout(ControlLayout.SCHEME_TOUCH)
            },
        ))
        ingame.addView(ui.label(tr("Auto-hide when not touched", "Автоскрытие без касаний"), top = 4))
        val (hide, setHide) = ui.segmented(LiveSettings.AUTO_HIDE_LABELS,
            LiveSettings.AUTO_HIDE_SECONDS.indexOf(live.padAutoHideSec).coerceAtLeast(0)) { i ->
            live.padAutoHideSec = LiveSettings.AUTO_HIDE_SECONDS[i]
            live.save(this)
        }
        ingame.addView(hide)
        val (opacity, opacityBar) = ui.slider(tr("Opacity", "Непрозрачность"), 20, 100, live.padOpacity, { "$it %" },
            onChange = { live.padOpacity = it },
            onDone = { live.save(this) },
            step = 5,
        )
        ingame.addView(opacity)
        ingame.addView(ui.body(tr("Hidden buttons keep working: the first touch both presses them and brings them back. The gear at " +
            "the bottom centre opens the settings right in the game.",
            "Скрытые кнопки продолжают работать: первое касание и нажимает, и возвращает их на экран. " +
            "Шестерёнка внизу по центру открывает настройки прямо в игре."), Cyber.DIM, 11f))
        liveSync += {
            setHud(live.hudMode)
            if (padSw.isChecked != live.padEnabled) padSw.isChecked = live.padEnabled
            setScheme(live.controlScheme)
            syncBar(sensBar, ui.sliderProgress(live.lookSens, LiveSettings.LOOK_SENS_MIN, LiveSettings.LOOK_SENS_MAX, 10))
            setHide(LiveSettings.AUTO_HIDE_SECONDS.indexOf(live.padAutoHideSec).coerceAtLeast(0))
            syncBar(opacityBar, ui.sliderProgress(live.padOpacity, 20, 100, 5))
        }
        col.addView(ingame, ui.panelLp())

        val ram = ui.panel(Cyber.RED)
        ram.addView(ui.header("04", tr("Memory for the game", "Память для игры"), "RAM"))
        val (ramSeg, _) = ui.segmented(MainActivity.GAME_RAM_LABELS, MainActivity.GAME_RAM_OPTIONS_MB.indexOf(gameRamMb).coerceAtLeast(0)) { i ->
            gameRamMb = MainActivity.GAME_RAM_OPTIONS_MB[i]
            savePrefs()
            refreshStatus()
        }
        ram.addView(ramSeg)
        ram.addView(ui.body(
            tr("How much memory the game may use. Below 10 GB the game turns on its low-memory mode (shorter " +
                "resource cache, less vegetation, fewer people and cars). On top of that the texture detail is " +
                "capped: 8 GB at most Medium, 6 GB at most Low, 4 GB one step below Low (each step needs about 4 " +
                "times less memory for large textures; the in-game menu keeps showing your choice), and the ray " +
                "tracing BLAS cache gets 700 / 525 / 350 MiB. Render targets, geometry and the game's CPU memory " +
                "do not depend on it. AUTO: the phone's own RAM (below 10 GB the limits of the nearest value " +
                "apply). Applies when the game starts.",
                "Сколько памяти может занимать игра. Меньше 10 ГБ — игра включает свой режим нехватки памяти " +
                "(короче кэш ресурсов, реже растительность, толпа и машины). Сверх этого ограничивается " +
                "детализация текстур: 8 ГБ — не выше «Среднего», 6 ГБ — не выше «Низкого», 4 ГБ — ещё на ступень " +
                "ниже «Низкого» (каждая ступень — примерно в 4 раза меньше памяти на крупные текстуры; меню игры " +
                "по-прежнему показывает ваш выбор), а кэш BLAS трассировки лучей получает 700 / 525 / 350 МиБ. " +
                "Рендер-таргеты, геометрия и память игры на CPU от настройки не зависят. АВТО — память телефона " +
                "(меньше 10 ГБ — ограничения ближайшего значения). Применяется при запуске игры."),
            Cyber.DIM, 11f,
        ))
        col.addView(ram, ui.panelLp())

        val cpu = ui.panel(Cyber.YELLOW)
        cpu.addView(ui.header("05", tr("CPU cores", "Ядра CPU"), "AFFINITY"))
        val cpuStatus = ui.body("", Cyber.TEXT, 12f)
        fun cpuText() { cpuStatus.text = tr("Cores available to the game: ${live.cpuSummary()}", "Игре доступны ядра: ${live.cpuSummary()}") }
        cpuText()
        cpu.addView(cpuStatus)
        val (grid, repaintCores) = ui.chips(LiveSettings.coreLabels(), 4, isOn = { live.coreEnabled(it) }) { i ->
            if (live.toggleCore(i)) { live.save(this); cpuText() }
            else Toast.makeText(this, tr("At least one core must stay on", "Должно остаться хотя бы одно ядро"), Toast.LENGTH_SHORT).show()
        }
        cpu.addView(grid, ui.full(View(this), 8))
        cpu.addView(ui.ghost(tr("All cores", "Все ядра"), Cyber.CYAN) {
            live.cpuMask = 0L
            live.save(this)
            cpuText()
            repaintCores()
        }, ui.full(View(this), 8))
        cpu.addView(ui.body(tr("All by default. The game does not use disabled cores (none of its threads). The clock shown is " +
            "the core's maximum. Also changeable in the game.",
            "По умолчанию — все. Отключённые ядра игра не использует (все её потоки). Частота — " +
            "максимум ядра. Меняется и в игре."), Cyber.DIM, 11f))
        liveSync += { cpuText(); repaintCores() }
        col.addView(cpu, ui.panelLp())

        val about = ui.panel(Cyber.DIM)
        about.addView(ui.header("06", tr("About", "О программе"), "BUILD"))
        about.addView(ui.stat(tr("Version", "Версия"), appVersion(), Cyber.TEXT))
        about.addView(ui.stat(tr("Package", "Пакет"), packageName, Cyber.TEXT))
        about.addView(ui.stat(tr("Device", "Устройство"), "${Build.MANUFACTURER} ${Build.MODEL}", Cyber.TEXT))
        about.addView(ui.stat("Android", "${Build.VERSION.RELEASE} (SDK ${Build.VERSION.SDK_INT})", Cyber.TEXT))
        about.addView(ui.stat("SoC", SocNames.display(), Cyber.TEXT))
        about.addView(ui.stat("CPU", LiveSettings.coreClassesText(), Cyber.TEXT))
        if (MainActivity.DEVICE_RAM_MB > 0) {
            about.addView(ui.stat("RAM", String.format(Locale.US, tr("%.1f GB", "%.1f ГБ"), MainActivity.DEVICE_RAM_MB / 1024.0), Cyber.TEXT))
        }
        col.addView(about, ui.panelLp())
        return col
    }

internal fun MainActivity.syncBar(bar: SeekBar, progress: Int) {
        if (bar.progress != progress) bar.progress = progress
    }

internal fun MainActivity.buildDebugPage(): View {
        val col = pageColumn()

        val master = ui.panel(Cyber.RED)
        master.addView(ui.header("01", tr("Debug mode", "Режим отладки"), "DEBUG"))
        master.addView(ui.toggle(
            tr("Apply debug settings", "Применять отладочные параметры"),
            tr("Off: the game starts clean, with no time limit, no TU_DEBUG / TU_AUTOTUNE / IR3 flags, no debug " +
                "logs, shader debugging or performance diagnostics. The values below stay saved.",
                "Выкл — игра запускается чисто: без лимита времени, без флагов TU_DEBUG / TU_AUTOTUNE / IR3, без " +
                "debug-логов, отладки шейдеров и диагностики производительности. Сами значения ниже сохраняются."),
            debugMode,
        ) { on ->
            debugMode = on
            debugBody.visibility = if (on) View.VISIBLE else View.GONE
            savePrefs()
            refreshStatus()
        }.first)
        col.addView(master, ui.panelLp())

        debugBody = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            visibility = if (debugMode) View.VISIBLE else View.GONE
        }
        col.addView(debugBody)

        val run = ui.panel(Cyber.YELLOW)
        run.addView(ui.header("02", tr("Diagnostic run", "Диагностический прогон"), "SIGALRM"))
        val limits = listOf(0, 15, 30)
        val (seg, _) = ui.segmented(listOf(tr("NO LIMIT", "БЕЗ ЛИМИТА"), tr("15 SEC", "15 СЕК"), tr("30 SEC", "30 СЕК")), limits.indexOf(alarmSec).coerceAtLeast(0)) { i ->
            alarmSec = limits[i]
            savePrefs()
            refreshStatus()
        }
        run.addView(seg)
        run.addView(ui.body(tr("15 / 30 sec: the game quits by itself on the timer and writes a report to the log.",
            "15 / 30 сек — игра сама завершается по таймеру и пишет отчёт в лог."), Cyber.DIM, 11f))
        debugBody.addView(run, ui.panelLp())

        val diag = ui.panel(Cyber.CYAN)
        diag.addView(ui.header("03", tr("Logs and diagnostics", "Логи и диагностика"), "DIAG"))
        diag.addView(ui.toggle(tr("Performance diagnostics", "Диагностика производительности"),
            tr("Frame GPU profile (GPU top), driver shader statistics and ir3 dumps in the log. Needed to " +
                "analyse logs; it has some overhead.",
                "GPU-профиль кадра (GPU top), статистика шейдеров драйвера и дампы ir3 в логе. Нужна для анализа " +
                "логов; у неё есть накладные расходы."), perfDiag) {
            perfDiag = it; savePrefs(); refreshStatus()
        }.first)
        diag.addView(ui.toggle(tr("Verbose debug logs", "Подробные Debug-логи"), tr("CYP_LOGD: many more lines in the log", "CYP_LOGD: заметно больше строк в логе"), debugLog) {
            debugLog = it; savePrefs(); refreshStatus()
        }.first)
        diag.addView(ui.toggle(tr("Shader debugging", "Отладка шейдеров"),
            tr("AIR dump of all stubs and a purple screen-output test", "Дамп AIR всех заглушек и фиолетовый тест вывода на экран"), shaderDebug) {
            shaderDebug = it; savePrefs(); refreshStatus()
        }.first)
        diag.addView(ui.toggle(tr("GPU breadcrumbs", "GPU breadcrumbs"),
            tr("For GPU crashes (DEVICE_LOST): marks every pass, dispatch and draw on the GPU, so the log names the one " +
                "that crashed and its buffers. Slower. Without it, only the run right after a crash records them.",
                "Для падений GPU (DEVICE_LOST): метка после каждого прохода, dispatch и draw, и лог называет тот, на " +
                "котором GPU упал, и его буферы. Медленнее. Без неё метки пишет только запуск сразу после падения."),
            gpuBreadcrumbs) {
            gpuBreadcrumbs = it; savePrefs(); refreshStatus()
        }.first)
        debugBody.addView(diag, ui.panelLp())

        val tu = ui.panel(Cyber.YELLOW)
        tu.addView(ui.header("04", "Turnip / ir3", "MESA"))
        tu.addView(ui.body(tr("Environment variables of the Mesa Turnip driver. Proprietary Qualcomm drivers ignore them; old " +
            "Turnip builds skip flags they do not know.",
            "Переменные окружения драйвера Mesa Turnip. Проприетарные драйверы Qualcomm их игнорируют; " +
            "старые сборки Turnip незнакомые флаги пропускают."), Cyber.MUTED, 11.5f))
        tuDebugValue = TextView(this).apply {
            setTextColor(Cyber.CYAN)
            textSize = 11.5f
            typeface = Cyber.MONO_BOLD
            background = CutCornerDrawable(0xFF0A0B10.toInt(), Cyber.LINE, dp(1).toFloat(), dp(8).toFloat())
            setPadding(dp(12), dp(10), dp(12), dp(10))
        }
        tu.addView(tuDebugValue, ui.full(View(this), 10))
        tu.addView(ui.row(
            ui.ghost(tr("Bannerlator preset", "Пресет Bannerlator"), Cyber.YELLOW) {
                tuFlags.clear()
                tuFlags += TuDebugFlags.BANNERLATOR_PRESET
                tuChecks.forEach { (name, cb) -> cb.isChecked = name in tuFlags }
                refreshTuDebug()
                savePrefs()
            },
            ui.ghost(tr("Reset", "Сбросить"), Cyber.RED) {
                tuFlags.clear()
                tuChecks.values.forEach { it.isChecked = false }
                tuDebugExtra.setText("")
                refreshTuDebug()
                savePrefs()
            },
        ))
        tu.addView(ui.body(tr("Bannerlator preset = noconform,sysmem.", "Пресет Bannerlator = noconform,sysmem."), Cyber.DIM, 11f))
        tu.addView(ui.label(tr("TU_AUTOTUNE_ALGO: sysmem / GMEM per render pass", "TU_AUTOTUNE_ALGO — sysmem / GMEM по рендер-пассам"), Cyber.YELLOW, 11f, top = 14))
        tuAutotuneBtn = ui.ghost(autotuneButtonLabel(), Cyber.YELLOW) { chooseAutotuneDialog() }
        tu.addView(tuAutotuneBtn, ui.full(View(this), 0))
        tu.addView(ui.body(tr("profiled times every pass on the GPU in both modes and keeps the faster one. The sysmem / gmem " +
            "flags below override this choice.",
            "profiled меряет время GPU каждого пасса в обоих режимах и оставляет быстрый. Флаги " +
            "sysmem / gmem ниже перекрывают этот выбор."), Cyber.DIM, 11f))
        tu.addView(ui.label(tr("IR3_SHADER_DEBUG: the ir3 shader compiler", "IR3_SHADER_DEBUG — компилятор шейдеров ir3"), Cyber.YELLOW, 11f, top = 14))
        ir3DebugBtn = ui.ghost(ir3DebugButtonLabel(), Cyber.YELLOW) { chooseIr3DebugDialog() }
        tu.addView(ir3DebugBtn, ui.full(View(this), 0))
        tu.addView(ui.body(tr("With a value set, a separate pipeline cache file is used: the first start compiles the shaders " +
            "again.",
            "Со значением используется свой файл кэша пайплайнов: первый запуск компилирует шейдеры " +
            "заново."), Cyber.DIM, 11f))
        for (group in TuDebugFlags.GROUPS) {
            tu.addView(ui.label(group.title, Cyber.YELLOW, 11f, top = 14))
            for (flag in group.flags) {
                val cb = ui.check(flag.name, flag.hint, flag.name in tuFlags) { on ->
                    if (on) tuFlags += flag.name else tuFlags -= flag.name
                    refreshTuDebug()
                    savePrefs()
                }
                tuChecks[flag.name] = cb
                tu.addView(cb)
            }
        }
        tu.addView(ui.label(tr("Extra TU_DEBUG flags (comma-separated)", "Дополнительные флаги TU_DEBUG (через запятую)"), top = 14))
        tuDebugExtra = ui.input(prefs().getString(LogStorage.KEY_TU_DEBUG_EXTRA, "") ?: "")
        tuDebugExtra.hint = tr("e.g. flag1,flag2", "напр. flag1,flag2")
        tuDebugExtra.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun afterTextChanged(s: Editable?) { refreshTuDebug() }
        })
        tu.addView(tuDebugExtra)
        refreshTuDebug()
        debugBody.addView(tu, ui.panelLp())

        // A/B of the runtime audit (docs/runtime-audit.md, phase 2): each switch brings back the old code path of
        // one change, to compare two runs of the same scene. Read when the game starts.
        val ab = ui.panel(Cyber.CYAN)
        ab.addView(ui.header("05", tr("Runtime A/B", "A/B рантайма"), "AUDIT"))
        ab.addView(ui.body(tr("Old code paths, to compare a run with and without a runtime change on the same scene. " +
            "Leave them off for normal play. Applied at the next game start.",
            "Старые пути кода, чтобы сравнить прогон с изменением рантайма и без него на одной сцене. Для обычной " +
            "игры оставьте выключенными. Применяются при следующем запуске игры."), Cyber.MUTED, 11.5f))
        fun abToggle(bit: Int, title: String, text: String) {
            ab.addView(ui.toggle(title, text, abFlags and bit != 0) { on ->
                abFlags = if (on) abFlags or bit else abFlags and bit.inv()
                savePrefs(); refreshStatus()
            }.first)
        }
        abToggle(CyPortJni.AB_LEGACY_RECORDING_LOCK, tr("Old recording lock", "Старая блокировка записи"),
            tr("Command buffers, commits, texture creation, blits, uploads and mipmaps take the global lock " +
                "exclusively again, as up to 0.1.222.",
                "Командные буферы, коммиты, создание текстур, блиты, загрузки и мипмапы снова берут глобальную " +
                "блокировку эксклюзивно, как до 0.1.222."))
        abToggle(CyPortJni.AB_LEGACY_RWLOCK, tr("Old shared lock", "Старый общий режим"),
            tr("The recording lock's shared mode is a pthread rwlock again (one cache line for all recording " +
                "threads), as up to 0.1.225.",
                "Общий режим блокировки записи снова на pthread rwlock (одна кэш-линия на все потоки записи), " +
                "как до 0.1.225."))
        abToggle(CyPortJni.AB_LEGACY_RECORD_PATHS, tr("Old recording paths", "Старые пути записи"),
            tr("Arguments ring under one mutex, all raster states re-sent, separate locks for PSO / viewport / " +
                "dispatch, command pools re-created, as up to 0.1.224.",
                "Кольцо аргументов под одним мьютексом, все состояния растеризации заново, отдельные захваты на " +
                "PSO / viewport / dispatch, пулы команд создаются заново, как до 0.1.224."))
        abToggle(CyPortJni.AB_LEGACY_DARWIN_SYNC, tr("Old Darwin semaphores", "Старые семафоры Darwin"),
            tr("dispatch and Mach semaphores and os_unfair_lock without the futex fast path, as up to 0.1.222.",
                "Семафоры dispatch и Mach и os_unfair_lock без быстрого пути на futex, как до 0.1.222."))
        abToggle(CyPortJni.AB_LEGACY_OBJC, tr("Old ObjC paths", "Старые пути ObjC"),
            tr("Autorelease pools allocated every time, class lookups and isKindOfClass under the global mutex, " +
                "no super-send cache, as up to 0.1.225.",
                "Пулы autorelease выделяются каждый раз, поиск классов и isKindOfClass под общим мьютексом, без " +
                "кэша super-вызовов, как до 0.1.225."))
        abToggle(CyPortJni.AB_LEGACY_VK_DISPATCH, tr("Old Vulkan dispatch", "Старые вызовы Vulkan"),
            tr("Vulkan device calls go through the loader's trampolines again instead of straight into the " +
                "driver, as up to 0.1.225.",
                "Вызовы Vulkan снова идут через переходники загрузчика, а не прямо в драйвер, как до 0.1.225."))
        abToggle(CyPortJni.AB_LEGACY_ADPF_MEASURE, tr("Old ADPF measure", "Старый замер ADPF"),
            tr("ADPF is told frame period minus waits against 0.9 x GPU time (always \"late\" when the GPU limits), " +
                "as up to 0.1.225. Only matters with ADPF on.",
                "ADPF получает период кадра минус ожидания против 0,9 × времени GPU (всегда «опаздываем», когда " +
                "упор в GPU), как до 0.1.225. Важно только при включённом ADPF."))
        abToggle(CyPortJni.AB_LEGACY_RUNTIME_THREADS, tr("Old runtime thread priority", "Старый приоритет потоков рантайма"),
            tr("Completion, pacer and audio threads keep the priority and timer slack they inherit, as up to 0.1.225.",
                "Потоки завершения, темпа и звука сохраняют унаследованные приоритет и timer slack, как до 0.1.225."))
        abToggle(CyPortJni.AB_LEGACY_SPATIAL_AUDIO, tr("Old spatial audio", "Старый пространственный звук"),
            tr("The game renders 36-channel ambisonics and the runtime plays two of the channels, as up to 0.1.225.",
                "Игра рендерит 36-канальную амбисонику, а рантайм играет два канала из неё, как до 0.1.225."))
        abToggle(CyPortJni.AB_LEGACY_PRIVATE_MAPPED, tr("Old Private buffers (mapped)", "Старые Private-буферы (отображённые)"),
            tr("Private Metal buffers get host-visible mapped memory, zeroed by the CPU, and -contents returns the " +
                "mapping, as up to 0.1.226.",
                "Private-буферы Metal снова получают отображённую в CPU память, обнуляются процессором, а -contents " +
                "возвращает отображение, как до 0.1.226."))
        abToggle(CyPortJni.AB_LEGACY_ALLOCATION, tr("Old memory allocation", "Старое выделение памяти"),
            tr("Every buffer and texture gets its own vkAllocateMemory on the game's thread (plus the small " +
                "texture pool), as up to 0.1.226, instead of ranges of shared blocks made in the background.",
                "Каждый буфер и текстура снова получают свой vkAllocateMemory в потоке игры (плюс малый пул " +
                "текстур), как до 0.1.226, вместо участков общих блоков, которые готовятся в фоне."))
        abToggle(CyPortJni.AB_LEGACY_MODULE_IDS, tr("No shader module identifiers", "Без идентификаторов шейдеров"),
            tr("Every pipeline build reads its shaders' SPIR-V from disk again, as up to 0.1.270, instead of first " +
                "asking the pipeline cache by module identifier (VK_EXT_shader_module_identifier).",
                "Каждая сборка pipeline снова читает SPIR-V шейдеров с диска, как до 0.1.270, а не сначала спрашивает " +
                "кэш pipeline'ов по идентификатору модуля (VK_EXT_shader_module_identifier)."))

        // Thread policy matrix (docs/runtime-audit.md D4, D2): experiments, off by default.
        ab.addView(ui.label(tr("Experiments: thread policy", "Опыты: политика потоков"), top = 14))
        abToggle(CyPortJni.EXP_BIG_CORE_AFFINITY, tr("Big cores for game threads", "Большие ядра для потоков игры"),
            tr("GameThread, the render workers and the runtime's frame threads are bound to every core but the " +
                "slowest class.",
                "GameThread, рабочие потоки рендера и потоки кадра рантайма привязаны ко всем ядрам, кроме самых " +
                "медленных."))
        abToggle(CyPortJni.EXP_STAGED_YIELD, tr("Staged sched_yield", "Ступенчатый sched_yield"),
            tr("The game's sched_yield pauses without a system call first, then yields, then sleeps 50 us in long " +
                "waits.",
                "sched_yield игры сначала ждёт без системного вызова, потом уступает ядро, а в долгих ожиданиях " +
                "спит 50 мкс."))
        abToggle(CyPortJni.EXP_NO_ROBUST_IMAGE, tr("robustImageAccess off", "robustImageAccess выключен"),
            tr("The driver no longer bounds-checks image reads and writes. May be faster on the Qualcomm driver; " +
                "if the GPU device is lost, turn it back on.",
                "Драйвер перестаёт проверять границы при чтении и записи текстур. Может быть быстрее на драйвере " +
                "Qualcomm; если устройство GPU теряется, включите обратно."))
        abToggle(CyPortJni.EXP_RAM_8GB, tr("Simulate an 8 GB phone", "Эмуляция телефона 8 ГБ"),
            tr("At start the game process takes the RAM above an 8 GB phone's as GPU memory (it cannot be swapped) " +
                "and keeps it; the game gets the 8 GB budgets. For memory tests on a phone with more RAM.",
                "При запуске процесс игры занимает ОЗУ сверх телефона на 8 ГБ памятью GPU (она не уходит в swap) и " +
                "держит её; игра получает бюджеты 8 ГБ. Для проверки памяти на телефоне, где ОЗУ больше."))
        abToggle(CyPortJni.EXP_ARGS_RING_DELAY, tr("Args ring delay (Adreno 830 test)", "Задержка кольца аргументов (тест Adreno 830)"),
            tr("A used block of the argument ring waits 16 more frames before it is reused. For the second test run " +
                "on Adreno 830 phones that lose the GPU device; slightly more memory.",
                "Использованный блок кольца аргументов ждёт ещё 16 кадров, прежде чем снова пойти в дело. Для " +
                "второго тестового запуска на телефонах с Adreno 830, где теряется устройство GPU; чуть больше памяти."))
        abToggle(CyPortJni.EXP_TURNIP_AUTO, tr("Turnip: GMEM allowed", "Turnip: разрешить GMEM"),
            tr("Turnip drivers only. Turnip picks GMEM or sysmem for each render pass itself instead of always sysmem. " +
                "May show single dark objects for a frame on some drivers. For the Adreno 830 crash test.",
                "Только для драйверов Turnip. Turnip сам выбирает GMEM или sysmem для каждого прохода вместо " +
                "постоянного sysmem. На некоторых драйверах возможны тёмные объекты на один кадр. Для теста " +
                "вылетов на Adreno 830."))
        ab.addView(ui.label(tr("CPU count told to the game", "Число ядер для игры"), top = 10))
        // "System" = the cores the game may use (all, or the "CPU cores" choice); then this phone's own count and the
        // two below it (the field holds up to 15).
        val cpuTop = LiveSettings.CPU_COUNT.coerceAtMost(15)
        val cpuValues = listOf(0) + (0..2).map { cpuTop - it }.filter { it >= 1 }
        val cpuNow = (abFlags and CyPortJni.EXP_CPU_COUNT_MASK) ushr CyPortJni.EXP_CPU_COUNT_SHIFT
        val (cpuSeg, _) = ui.segmented(listOf(tr("System", "Система")) + cpuValues.drop(1).map { it.toString() },
            cpuValues.indexOf(cpuNow).coerceAtLeast(0), Cyber.CYAN) { i ->
            abFlags = (abFlags and CyPortJni.EXP_CPU_COUNT_MASK.inv()) or
                (cpuValues[i] shl CyPortJni.EXP_CPU_COUNT_SHIFT)
            savePrefs(); refreshStatus()
        }
        ab.addView(cpuSeg, ui.full(cpuSeg, 6))
        debugBody.addView(ab, ui.panelLp())
        return col
    }

internal fun MainActivity.refreshTuDebug() {
        if (!isTuDebugViewReady) return
        val v = tuDebugString()
        tuDebugValue.text = if (v.isEmpty()) tr("TU_DEBUG not set", "TU_DEBUG не задан") else "TU_DEBUG=$v"
    }

    /** What the debug tab adds to the next launch ("" = nothing: the switch is off or nothing is set). */
internal fun MainActivity.debugSummary(driver: DriverStore.Driver?): String {
        if (!debugMode) return ""
        val parts = ArrayList<String>()
        if (alarmSec != 0) parts += tr("limit $alarmSec s", "лимит $alarmSec с")
        val tu = tuDebugString()
        if (tu.isNotEmpty()) parts += "TU_DEBUG=$tu"
        if (driver != null && driver.isMesa && tuAutotune.isNotEmpty()) parts += "autotune=$tuAutotune"
        if (driver != null && driver.isMesa && ir3Debug.isNotEmpty()) parts += "ir3=$ir3Debug"
        if (perfDiag) parts += tr("diagnostics", "диагностика")
        if (debugLog) parts += tr("debug log", "debug-лог")
        if (shaderDebug) parts += tr("shader debugging", "отладка шейдеров")
        if (gpuBreadcrumbs) parts += "GPU breadcrumbs"
        if (abFlags != 0) parts += "A/B 0x" + Integer.toHexString(abFlags)
        return parts.joinToString(" · ")
    }
