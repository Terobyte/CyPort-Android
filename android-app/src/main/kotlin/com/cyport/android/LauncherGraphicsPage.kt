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

    /** Long side / short side of this phone's screen. */
internal fun MainActivity.screenAspect(): Double {
        val b = windowManager.currentWindowMetrics.bounds
        return maxOf(b.width(), b.height()).toDouble() / minOf(b.width(), b.height()).coerceAtLeast(1)
    }

internal fun MainActivity.resolutionLabel(): String {
        val (name, w, h) = GameActivity.resolutionForHeight(renderHeight)
        val aspect = screenAspect()
        return if (widescreen && aspect > 16.0 / 9.0 + 0.01) tr("$name · ${GameActivity.wideWidth(h, aspect)}×$h (wide)", "$name · ${GameActivity.wideWidth(h, aspect)}×$h (широкий)")
        else "$name · $w×$h"
    }

internal fun MainActivity.chooseResolutionDialog() {
        val items = GameActivity.RESOLUTIONS.map { (name, w, h) -> "$name — $w×$h" }.toTypedArray()
        val current = GameActivity.RESOLUTIONS.indexOfFirst { it.third == renderHeight }
        AlertDialog.Builder(this)
            .setTitle(tr("Render resolution", "Разрешение рендера"))
            .setSingleChoiceItems(items, current) { dlg, which ->
                renderHeight = GameActivity.RESOLUTIONS[which].third
                resolutionBtn.text = resolutionLabel()
                savePrefs()
                refreshStatus()
                dlg.dismiss()
            }
            .setNegativeButton(tr("Cancel", "Отмена"), null)
            .show()
    }

internal fun MainActivity.buildGraphicsPage(): View {
        val col = pageColumn()

        val drv = ui.panel(Cyber.CYAN)
        drv.addView(ui.header("01", tr("Vulkan driver", "Драйвер Vulkan"), "ADRENOTOOLS"))
        driversBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        drv.addView(driversBox)
        drv.addView(ui.primary(tr("+ Install from .zip", "+ Установить из .zip"), Cyber.CYAN) { pickDriverZip() }, ui.full(View(this), 12))
        drv.addView(ui.body(
            tr("adrenotools packages (.zip with meta.json): Mesa Turnip, Qualcomm. If the driver fails to load, " +
                "the game starts on the system driver and the log says why.",
                "Пакеты adrenotools (.zip с meta.json): Mesa Turnip, Qualcomm. Если драйвер не загрузится, игра " +
                "запустится на системном — причина будет в логе."),
            Cyber.DIM, 11f,
        ))
        col.addView(drv, ui.panelLp())

        val turbo = ui.panel(Cyber.RED)
        turbo.addView(ui.header("02", "GPU Turbo", "KGSL"))
        val adreno = File("/dev/kgsl-3d0").exists()
        val (turboSeg, sel) = ui.segmented(LiveSettings.TURBO_LABELS, live.gpuTurbo, Cyber.RED) { i ->
            // Not an Adreno phone: there is no KGSL device to ask (the runtime's request would only log a failure).
            live.gpuTurbo = if (adreno) i else LiveSettings.TURBO_OFF
            if (!adreno) turboSelect(LiveSettings.TURBO_OFF)
            savePrefs()
            refreshStatus()
        }
        turboSelect = sel
        liveSync += { turboSelect(live.gpuTurbo) }
        turbo.addView(turboSeg, ui.full(turboSeg, 8))
        turbo.addView(ui.body(
            tr("Adreno only (KGSL). MAX CLOCK: while the game shows frames the GPU is held at the highest clock that " +
                "heat and the battery still allow; the memory clock keeps adapting and the request ends by itself " +
                "when the game stops. AWAKE: the GPU never powers down and its frequency control is switched off (the " +
                "GPU Turbo of earlier versions). Both add heat, so a hot phone throttles sooner; compare with OFF. " +
                "Also switchable in the game.",
                "Только Adreno (KGSL). МАКС. ЧАСТОТА: пока игра показывает кадры, GPU держит самую высокую частоту, " +
                "какую ещё позволяют нагрев и батарея; частота памяти подстраивается как обычно, запрос снимается " +
                "сам, когда игра останавливается. НЕ СПАТЬ: GPU не выключается, управление его частотой отключено " +
                "(GPU Turbo прежних версий). Оба режима греют сильнее, и горячий телефон раньше сбросит частоты; " +
                "сравнивайте с ВЫКЛ. Переключается и в игре."),
            Cyber.DIM, 11f,
        ))
        if (!adreno) {
            turbo.addView(ui.body(tr("Not available: this phone's GPU is not an Adreno.",
                "Недоступно: GPU этого телефона — не Adreno."), Cyber.DIM, 11f))
        }
        col.addView(turbo, ui.panelLp())

        col.addView(buildFrameGenPanel(), ui.panelLp())

        // The engine's graphics switches moved into the game itself (gear -> "ГРАФИКА ИГРЫ": presets per group,
        // applied while the game runs). The user.ini editor and the Potato preset of earlier builds are gone; a
        // user.ini they left behind is still applied at every start, so it is shown here until it is removed.
        val gfx = ui.panel(Cyber.CYAN)
        gfx.addView(ui.header("04", tr("Game graphics", "Графика игры"), tr("IN GAME", "В ИГРЕ")))
        gfx.addView(ui.body(
            tr("Shadows, fog, reflections, lighting, anti-aliasing and effects are switched right in the game: " +
                "gear → GRAPHICS. Each group has presets from OFF to ULTRA; they change on the fly and the choice " +
                "is remembered.",
                "Тени, туман, отражения, освещение, сглаживание и эффекты переключаются прямо в игре: шестерёнка → " +
                "«ГРАФИКА ИГРЫ». У каждой группы пресеты от ВЫКЛ до УЛЬТРА, меняются на лету, выбор запоминается."),
            Cyber.MUTED, 11.5f,
        ))
        // The game's MetalFX upscaler: which implementation runs it (0.1.237); also in the in-game panel.
        gfx.addView(ui.label(tr("MetalFX upscaler (game)", "Апскейлер MetalFX (игры)"), top = 8))
        val (mfxSeg, setMfx) = ui.segmented(LiveSettings.MTLFX_LABELS, live.mtlfxUpscaler, Cyber.CYAN) { i ->
            live.mtlfxUpscaler = i
            live.save(this)
        }
        liveSync += { setMfx(live.mtlfxUpscaler) }
        gfx.addView(mfxSeg, ui.full(mfxSeg, 8))
        gfx.addView(ui.body(
            tr("When MetalFX is the upscaler chosen in the game's graphics menu. OURS: the port's temporal upscaler " +
                "with sharpening. SGSR 2: Snapdragon Game Super Resolution 2 (Qualcomm), built for phone GPUs, no " +
                "sharpening. Also switchable in the game.",
                "Когда в графическом меню игры выбран апскейлер MetalFX. НАШ — временной апскейлер порта с резкостью. " +
                "SGSR 2 — Snapdragon Game Super Resolution 2 (Qualcomm), сделан для GPU телефонов, без резкости. " +
                "Переключается и в игре."),
            Cyber.DIM, 11f,
        ))
        val oldIni = File(dataDir(), "config_overrides/user.ini")
        if (oldIni.exists()) {
            val note = ui.body(tr("A user.ini from an old version was found: it is applied at every start and may conflict with the " +
                "presets.",
                "Найден user.ini от старой версии: он применяется при каждом запуске и может " +
                "спорить с пресетами."), Cyber.RED, 11.5f)
            gfx.addView(note)
            var del: View? = null
            del = ui.ghost(tr("Delete the old user.ini", "Удалить старый user.ini"), Cyber.RED) {
                oldIni.delete()
                note.text = tr("The old user.ini was deleted.", "Старый user.ini удалён.")
                note.setTextColor(Cyber.MUTED)
                del?.visibility = View.GONE
            }
            gfx.addView(del, ui.full(View(this), 8))
        }
        addGpuFaultNote(gfx)
        col.addView(gfx, ui.panelLp())

        // Low latency and ADPF: launcher settings since 0.1.198 (the markers cyport_no_low_latency / cyport_adpf
        // are gone), also in the in-game panel, applied while the game runs.
        val pace = ui.panel(Cyber.YELLOW)
        pace.addView(ui.header("05", tr("Latency and power", "Задержка и энергия"), "LATENCY / ADPF"))
        val (latRow, latSw) = ui.toggle(
            tr("Low latency", "Низкая задержка (Low latency)"),
            tr("Without frame generation, the next frame starts only when the GPU is ready to take it: faster " +
                "response, but ~6 fps less when GPU-bound. Also switchable in the game.",
                "Без генерации кадров следующий кадр начинается, только когда GPU готов его взять: отклик быстрее, но " +
                "при упоре в GPU ~6 fps меньше. Переключается и в игре."),
            live.lowLatency,
        ) { live.lowLatency = it; live.save(this) }
        liveSync += { if (latSw.isChecked != live.lowLatency) latSw.isChecked = live.lowLatency }
        pace.addView(latRow)
        pace.addView(ui.label(tr("ADPF (Android performance hints)", "ADPF (подсказки нагрузки Android)"), top = 6))
        val (adpfSeg, setAdpf) = ui.segmented(LiveSettings.ADPF_LABELS, live.adpf, Cyber.CYAN) { i ->
            live.adpf = i
            live.save(this)
        }
        liveSync += { setAdpf(live.adpf) }
        pace.addView(adpfSeg, ui.full(adpfSeg, 8))
        pace.addView(ui.body(
            tr("Android learns how much of the frame time the CPU needs and can lower core clocks while the CPU " +
                "keeps up with the GPU: less heat. ECO also asks Android to save power (Android 15+). On by " +
                "default. Also switchable in the game.",
                "Android узнаёт, сколько времени кадра нужно CPU, и может снижать частоты ядер, пока CPU успевает за " +
                "GPU: меньше нагрев. «Эконом» — ещё и просьба беречь энергию (Android 15+). По умолчанию включено. " +
                "Переключается и в игре."),
            Cyber.DIM, 11f,
        ))
        col.addView(pace, ui.panelLp())
        return col
    }

    /**
     * shader_cache/v<N>/gpu_faults.txt: one "<tag> e<epoch> d=<driver> <context>" line per GPU fault the runtime blamed
     * on a shader. With two lines for one driver (runtime kGpuFaultStrikes) the shader runs there as an empty stub
     * and the picture is incomplete: in 0.1.176-0.1.189 the volumetric fog (cs:9e8b) was such a stub on Turnip for
     * hours unnoticed. The list is shown here with a reset. Lines of an older retry epoch still show until the next
     * game start drops them.
     */
internal fun MainActivity.addGpuFaultNote(panel: LinearLayout) {
        val files = shaderCacheDir().listFiles { f -> f.isDirectory && f.name.matches(Regex("v\\d+")) }
            ?.map { File(it, "gpu_faults.txt") }?.filter { it.isFile } ?: emptyList()
        val counts = LinkedHashMap<String, Int>()
        for (f in files) {
            val lines = try { f.readLines() } catch (_: Exception) { emptyList() }
            for (line in lines) {
                val parts = line.trim().split(' ')
                val tag = parts.firstOrNull() ?: continue
                if (tag.length != 15 || tag[2] != ':') continue
                val drv = parts.firstOrNull { it.startsWith("d=") }?.substring(2) ?: tr("driver not recorded", "драйвер не записан")
                val key = "$tag ($drv)"
                counts[key] = (counts[key] ?: 0) + 1
            }
        }
        if (counts.isEmpty()) return
        val stubs = counts.count { it.value >= 2 }
        val list = counts.entries.joinToString("\n") { (k, n) ->
            tr("  $k: $n faults — ", "  $k: сбоев $n — ") +
                if (n >= 2) tr("DISABLED (stub)", "ОТКЛЮЧЁН (заглушка)") else tr("works, under suspicion", "работает, под подозрением")
        }
        val note = ui.body(
            (if (stubs > 0) tr("Shaders disabled after GPU faults: the in-game picture is incomplete (for example, cs:9e8b is " +
                "the volumetric fog). ",
                "Шейдеры, отключённые после сбоев GPU: картинка в игре неполная (например, cs:9e8b — " +
                "объёмный туман). ") else tr("Shaders suspected in GPU faults. ", "Шейдеры, на которые падало подозрение при сбоях GPU. ")) +
                tr("A reset brings them back; if a shader really crashes the GPU, it is disabled again after two " +
                    "faults.\n$list",
                    "Сброс вернёт их; если шейдер действительно роняет GPU, после двух сбоев он отключится снова.\n$list"),
            if (stubs > 0) Cyber.RED else Cyber.MUTED, 11.5f,
        )
        panel.addView(note)
        var del: View? = null
        del = ui.ghost(tr("Reset the GPU fault list", "Сбросить список сбоев GPU"), Cyber.RED) {
            val ok = files.all { !it.exists() || it.delete() }
            note.text = if (ok) tr("GPU fault list reset: all shaders run for real from the next start.",
                "Список сбоев GPU сброшен: все шейдеры работают по-настоящему со следующего запуска.")
            else tr("Could not delete the GPU fault list (is the game running?).",
                "Не удалось удалить список сбоев GPU (игра запущена?).")
            note.setTextColor(Cyber.MUTED)
            if (ok) del?.visibility = View.GONE
        }
        panel.addView(del, ui.full(View(this), 8))
    }

    /** The player's own Lossless.dll, copied into the app's data (never part of the APK). */
internal fun MainActivity.lsfgDll(): File = File(dataDir(), "lsfg/Lossless.dll")


internal fun MainActivity.buildFrameGenPanel(): View {
        val fg = ui.panel(Cyber.YELLOW)
        fg.addView(ui.header("03", tr("Frame generation", "Генерация кадров"), "LSFG"))
        fg.addView(ui.body(
            tr("Frames inserted between the game's frames by LSFG (Lossless Scaling 3.1). Its shaders come from your " +
                "own Lossless.dll (in the folder of the Lossless Scaling program installed through Steam), which is " +
                "not part of the app: without it there is no frame generation.",
                "Вставные кадры между кадрами игры — LSFG (Lossless Scaling 3.1). Шейдеры берутся из вашего файла " +
                "Lossless.dll (папка установленной в Steam программы Lossless Scaling), в приложение он не входит: " +
                "без него генерации кадров нет."),
            Cyber.MUTED, 11.5f,
        ))
        lsfgStatusText = TextView(this).apply {
            textSize = 11f
            typeface = Cyber.MONO
            setPadding(0, dp(8), 0, 0)
        }
        fg.addView(lsfgStatusText)
        fg.addView(ui.row(
            ui.ghost(tr("Choose Lossless.dll", "Выбрать Lossless.dll"), Cyber.CYAN) {
                startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    type = "*/*"
                }, MainActivity.REQ_PICK_LSFG)
            },
            ui.ghost(tr("Delete", "Удалить"), Cyber.RED) {
                File(dataDir(), "lsfg").deleteRecursively()
                refreshLsfg()
                refreshStatus()
            },
        ))
        fg.addView(ui.label(tr("Frame multiplier", "Множитель кадров")))
        val (mult, setMult) = ui.segmented(LiveSettings.FRAME_GEN_LABELS,
            LiveSettings.FRAME_GEN_VALUES.indexOf(live.frameGen).coerceAtLeast(0)) { i ->
            live.frameGen = LiveSettings.FRAME_GEN_VALUES[i]
            savePrefs()
            refreshStatus()
        }
        fg.addView(mult)
        fg.addView(ui.label(tr("Motion field resolution (Flow Scale, LSFG only)", "Разрешение поля движения (Flow Scale, только LSFG)")))
        val (flow, setFlow) = ui.segmented(LiveSettings.FG_FLOW_VALUES.map { "$it %" },
            LiveSettings.FG_FLOW_VALUES.indexOf(live.fgFlow).coerceAtLeast(0)) { i ->
            live.fgFlow = LiveSettings.FG_FLOW_VALUES[i]
            savePrefs()
        }
        fg.addView(flow)
        fg.addView(ui.label(tr("Mode", "Режим")))
        val (perf, setPerf) = ui.segmented(listOf("PERFORMANCE", "QUALITY"), if (live.fgPerformance) 0 else 1) { i ->
            live.fgPerformance = i == 0
            savePrefs()
        }
        fg.addView(perf)
        liveSync += {
            setMult(LiveSettings.FRAME_GEN_VALUES.indexOf(live.frameGen).coerceAtLeast(0))
            setFlow(LiveSettings.FG_FLOW_VALUES.indexOf(live.fgFlow).coerceAtLeast(0))
            setPerf(if (live.fgPerformance) 0 else 1)
        }
        fg.addView(ui.body(tr("Smoother picture, but the response comes one game frame later, and generation takes GPU time. " +
            "The first LSFG start with a new DLL translates the shaders (a few seconds, in the background). Mode: " +
            "LSFG's performance / quality network. All of this can also be switched in the game.",
            "Плавнее картинка, но отклик позже на кадр игры и генерация занимает время GPU. Первый запуск " +
            "LSFG с новым DLL транслирует шейдеры (несколько секунд, в фоне). Режим: сеть LSFG производительность / " +
            "качество. Всё это переключается и в игре."),
            Cyber.DIM, 11f))

        // The game's own frame generation (its "MetalFX" setting): which generator makes the frame (0.1.201).
        fg.addView(ui.label(tr("Game frame generation (MetalFX): generator", "Генерация кадров игры (MetalFX): генератор"), top = 10))
        val (gfgSeg, setGfg) = ui.segmented(LiveSettings.GAME_FG_LABELS, LiveSettings.gameFgIndex(live.gameFgEngine),
            Cyber.CYAN) { i ->
            live.gameFgEngine = LiveSettings.GAME_FG_CHOICES[i]
            live.save(this)
        }
        fg.addView(gfgSeg, ui.full(gfgSeg, 8))
        liveSync += { setGfg(LiveSettings.gameFgIndex(live.gameFgEngine)) }
        fg.addView(ui.body(tr("Works when Graphics → Frame Generation → MetalFX is chosen in the game. The frame is built " +
            "without the interface, between two real ones, and shown before the new one (as MetalFX does); the " +
            "game draws the interface over it itself. METALFX: as the game intends, from the game's motion " +
            "vectors (with the MetalFX upscaler) and depth, from the camera without them. CAMERA: from camera " +
            "motion only (moving objects stand still). LSFG: on the frame without the interface (needs " +
            "Lossless.dll); the multiplier above can stay off. Also switchable in the game.",
            "Работает, когда в игре выбрано Графика → Генерация кадров → MetalFX. Кадр строится без " +
            "интерфейса — между двумя настоящими, показывается перед новым (как в MetalFX); интерфейс игра рисует " +
            "поверх сама. METALFX: как задумано в игре — по векторам движения игры (при апскейлере MetalFX) и " +
            "глубине, без них по камере. КАМЕРА: только по движению камеры (движущиеся объекты стоят). LSFG: на " +
            "кадре без интерфейса (нужен Lossless.dll); множитель выше можно оставить выключенным. Переключается и в " +
            "игре."), Cyber.DIM, 11f))

        // The game's FSR 3 frame generation: always in the game's Frame Generation menu since 0.1.243 (0.1.238-0.1.242
        // behind a launcher test switch). It needs AMD FSR 3 in Resolution Scaling (the game's own upscaler, which
        // gives the generator its sizes; always listed and the first-run default since 0.1.241).
        fg.addView(ui.label(tr("Game frame generation (FSR 3)", "Генерация кадров игры (FSR 3)"), top = 10))
        fg.addView(ui.body(tr("In the game: Graphics → Resolution Scaling = AMD FSR 3, then Frame Generation = FSR 3. " +
            "With MetalFX or FSR 2 scaling the generator has no frame size and its extra frames are copies. The game " +
            "paces the two frames itself. While any frame generation runs, the screen is asked for its fastest " +
            "refresh rate if the system allows it.",
            "В игре: Графика → Масштабирование = AMD FSR 3, затем Генерация кадров = FSR 3. С MetalFX или FSR 2 " +
            "у генератора нет размера кадра, и добавленные кадры будут копиями. Кадры по времени расставляет сама " +
            "игра. Пока работает любая генерация кадров, у экрана запрашивается максимальная частота, если система " +
            "её разрешает."), Cyber.DIM, 11f))
        return fg
    }

internal fun MainActivity.refreshLsfg() {
        if (!isLsfgStatusReady) return
        val f = lsfgDll()
        if (f.exists()) {
            lsfgStatusText.text = tr("Lossless.dll: ${f.length() / 1024} KiB, installed", "Lossless.dll: ${f.length() / 1024} KiB, установлен")
            lsfgStatusText.setTextColor(Cyber.GREEN)
        } else {
            lsfgStatusText.text = tr("Lossless.dll not chosen: frame generation (LSFG) is unavailable",
                "Lossless.dll не выбран — генерация кадров (LSFG) недоступна")
            lsfgStatusText.setTextColor(Cyber.YELLOW)
        }
    }

    /** Copies the picked file into the app's data after checking that it is a Windows DLL. */
internal fun MainActivity.installLsfgDll(uri: Uri) {
        val name = displayName(uri)
        Thread {
            val result = runCatching {
                val dir = File(dataDir(), "lsfg").apply { mkdirs() }
                val tmp = File(dir, "Lossless.dll.tmp")
                contentResolver.openInputStream(uri)?.use { input -> tmp.outputStream().use { input.copyTo(it) } }
                    ?: error(tr("the file cannot be opened", "файл не открывается"))
                val head = ByteArray(2)
                tmp.inputStream().use { it.read(head) }
                if (tmp.length() < 64 * 1024 || head[0] != 'M'.code.toByte() || head[1] != 'Z'.code.toByte()) {
                    tmp.delete()
                    error(tr("this is not Lossless.dll (no MZ header, or the file is too small)",
                        "это не Lossless.dll (нет заголовка MZ или файл слишком мал)"))
                }
                val target = lsfgDll()
                target.delete()
                // The translated shaders belong to the previous file.
                File(dir, "shaders.cache").delete()
                if (!tmp.renameTo(target)) error(tr("could not save the file", "не удалось сохранить файл"))
                target.length()
            }
            runOnUiThread {
                result.onSuccess { size ->
                    Toast.makeText(this, tr("$name installed (${size / 1024} KiB)", "$name установлен (${size / 1024} KiB)"), Toast.LENGTH_LONG).show()
                }.onFailure { e ->
                    AlertDialog.Builder(this).setTitle("Lossless.dll").setMessage("$name: ${e.message}")
                        .setPositiveButton("OK", null).show()
                }
                refreshLsfg()
                refreshStatus()
            }
        }.start()
    }

internal fun MainActivity.refreshDrivers() {
        val drivers = DriverStore.list(this)
        if (driverId.isNotEmpty() && drivers.none { it.id == driverId }) {
            driverId = DriverStore.SYSTEM_ID
            savePrefs()
        }
        driversBox.removeAllViews()
        driversBox.addView(driverRow(null))
        drivers.forEach { driversBox.addView(driverRow(it)) }
        refreshStatus()
    }

internal fun MainActivity.driverRow(d: DriverStore.Driver?): View {
        val id = d?.id ?: DriverStore.SYSTEM_ID
        val on = id == driverId
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = CutCornerDrawable(
                if (on) 0x1AFCEE0A else 0x00000000,
                if (on) Cyber.YELLOW else Cyber.LINE,
                dp(1).toFloat(), dp(10).toFloat(),
            )
            setPadding(dp(12), dp(10), dp(8), dp(10))
            setOnClickListener { chooseDriver(d) }
        }
        row.addView(TextView(this).apply {
            text = if (on) "◉" else "○"
            setTextColor(if (on) Cyber.YELLOW else Cyber.DIM)
            textSize = 18f
            setPadding(0, 0, dp(10), 0)
        })
        val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        texts.addView(TextView(this).apply {
            text = d?.name ?: tr("System driver", "Системный драйвер")
            setTextColor(if (on) Cyber.YELLOW else Cyber.TEXT)
            textSize = 14f
            typeface = Cyber.SANS_MED
        })
        val meta = if (d == null) {
            "VENDOR HAL · /vendor/lib64/hw"
        } else {
            listOf(d.vendor, d.driverVersion, "${d.sizeBytes / (1024 * 1024)} MiB", d.libraryName)
                .filter { it.isNotBlank() }.joinToString(" · ")
        }
        texts.addView(TextView(this).apply {
            text = meta.uppercase()
            setTextColor(Cyber.MUTED)
            textSize = 9.5f
            typeface = Cyber.MONO
            setPadding(0, dp(2), 0, 0)
        })
        if (d != null && d.description.isNotBlank() && d.description != d.name) {
            texts.addView(TextView(this).apply {
                text = d.description
                setTextColor(Cyber.DIM)
                textSize = 11f
                maxLines = 2
                setPadding(0, dp(3), 0, 0)
            })
        }
        if (d != null && d.minApi > Build.VERSION.SDK_INT) {
            texts.addView(TextView(this).apply {
                text = tr("NEEDS ANDROID API ${d.minApi}+", "ТРЕБУЕТ ANDROID API ${d.minApi}+")
                setTextColor(Cyber.RED)
                textSize = 9.5f
                typeface = Cyber.MONO_BOLD
            })
        }
        row.addView(texts, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        if (d != null) {
            row.addView(TextView(this).apply {
                text = "✕"
                setTextColor(Cyber.RED)
                textSize = 16f
                gravity = Gravity.CENTER
                setPadding(dp(12), dp(6), dp(6), dp(6))
                setOnClickListener { confirmDeleteDriver(d) }
            })
        }
        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(4), 0, dp(4))
            addView(row)
        }
    }

internal fun MainActivity.chooseDriver(d: DriverStore.Driver?) {
        driverId = d?.id ?: DriverStore.SYSTEM_ID
        savePrefs()
        refreshDrivers()
        if (d != null && d.minApi > Build.VERSION.SDK_INT) {
            Toast.makeText(this, tr("The driver needs API ${d.minApi}+, this device has ${Build.VERSION.SDK_INT}",
                "Драйвер рассчитан на API ${d.minApi}+, у вас ${Build.VERSION.SDK_INT}"), Toast.LENGTH_LONG).show()
        }
    }

internal fun MainActivity.confirmDeleteDriver(d: DriverStore.Driver) {
        AlertDialog.Builder(this)
            .setTitle(tr("Delete the driver?", "Удалить драйвер?"))
            .setMessage(tr("${d.name}\n${d.dir.absolutePath}\n\nThe driver's files will be deleted from the app's storage.",
                "${d.name}\n${d.dir.absolutePath}\n\nФайлы драйвера будут удалены из памяти приложения."))
            .setPositiveButton(tr("Delete", "Удалить")) { _, _ ->
                if (!DriverStore.delete(this, d.id)) Toast.makeText(this, tr("Could not delete", "Не удалось удалить"), Toast.LENGTH_SHORT).show()
                if (driverId == d.id) driverId = DriverStore.SYSTEM_ID
                savePrefs()
                refreshDrivers()
            }
            .setNegativeButton(tr("Cancel", "Отмена"), null)
            .show()
    }

internal fun MainActivity.pickDriverZip() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream"))
        }
        startActivityForResult(intent, MainActivity.REQ_PICK_DRIVER)
    }

internal fun MainActivity.displayName(uri: Uri): String {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0)?.let { return it }
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "file"
    }

internal fun MainActivity.installDriver(uri: Uri) {
        val name = displayName(uri)
        val progress = AlertDialog.Builder(this)
            .setTitle(tr("Installing the driver", "Установка драйвера"))
            .setMessage(tr("Unpacking $name…", "Распаковка $name…"))
            .setCancelable(false)
            .show()
        Thread {
            val result = runCatching { DriverStore.install(this, uri, name) }
            runOnUiThread {
                progress.dismiss()
                result.onSuccess { d ->
                    driverId = d.id
                    savePrefs()
                    refreshDrivers()
                    Toast.makeText(this, tr("Installed and selected: ${d.name}", "Установлен и выбран: ${d.name}"), Toast.LENGTH_LONG).show()
                }.onFailure { e ->
                    AlertDialog.Builder(this)
                        .setTitle(tr("Could not install", "Не удалось установить"))
                        .setMessage("$name\n\n${e.message ?: e.javaClass.simpleName}")
                        .setPositiveButton("OK", null)
                        .show()
                }
            }
        }.start()
    }
