package com.cyport.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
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

internal fun MainActivity.buildLogsPage(): View {
        val col = pageColumn()
        val panel = ui.panel(Cyber.CYAN)
        panel.addView(ui.header("01", tr("Run log", "Журнал запуска"), "LOG"))
        logMetaText = TextView(this).apply {
            setTextColor(Cyber.MUTED)
            textSize = 10.5f
            typeface = Cyber.MONO
            setPadding(0, 0, 0, dp(6))
        }
        panel.addView(logMetaText)
        panel.addView(ui.row(
            ui.ghost(tr("Share", "Поделиться"), Cyber.YELLOW) { shareCurrentLog() },
            ui.ghost(tr("To Downloads", "В Загрузки")) { exportCurrentLog() },
        ))
        panel.addView(ui.row(
            ui.ghost(tr("All logs", "Все логи")) { chooseLogDialog() },
            ui.ghost(tr("Copy", "Копировать")) { copyTailToClipboard() },
            ui.ghost(tr("Refresh", "Обновить")) { loadLatestOrSelectedLog(forceLatest = true) },
            gap = 6,
        ))
        logPreviewText = TextView(this).apply {
            setTextColor(0xFFC9F7FF.toInt())
            textSize = 10f
            typeface = Cyber.MONO
            background = CutCornerDrawable(0xFF050608.toInt(), Cyber.LINE, dp(1).toFloat(), dp(10).toFloat())
            setPadding(dp(10), dp(10), dp(10), dp(10))
            setTextIsSelectable(true)
        }
        panel.addView(logPreviewText, ui.full(View(this), 10))
        col.addView(panel, ui.panelLp())
        return col
    }

internal fun MainActivity.logsDir(): File = LogStorage.getLogsDir(this)


internal fun MainActivity.allLogFiles(): List<File> =
        logsDir().listFiles { f -> f.isFile && f.name.endsWith(".log") }?.toList().orEmpty()

internal fun MainActivity.loadLatestOrSelectedLog(forceLatest: Boolean) {
        if (!isLogViewReady) return
        val logs = allLogFiles()
        if (forceLatest || selectedLogFile == null || !selectedLogFile!!.exists()) {
            val saved = prefs().getString(LogStorage.KEY_LAST_LOG, null)?.let { File(it) }?.takeIf { it.exists() }
            selectedLogFile = logs.firstOrNull() ?: saved
        }
        val f = selectedLogFile
        if (f == null || !f.exists()) {
            logMetaText.text = tr("NO LOGS YET\n${logsDir().absolutePath}", "ЛОГОВ ПОКА НЕТ\n${logsDir().absolutePath}")
            logPreviewText.text = tr("> the tail of the log appears here after a run or a crash_", "> после запуска или краша здесь появится хвост лога_")
            return
        }
        val lines = runCatching { f.readLines() }.getOrElse { listOf(tr("Read error: ${it.message}", "Ошибка чтения: ${it.message}")) }
        val tailCount = 150
        val tail = if (lines.size > tailCount) lines.takeLast(tailCount) else lines
        logMetaText.text = tr("${f.name} · ${f.length() / 1024} KB · ${lines.size} lines\n${f.parent}",
            "${f.name} · ${f.length() / 1024} KB · ${lines.size} строк\n${f.parent}")
        logPreviewText.text = if (lines.size > tailCount) {
            tr("… last $tailCount of ${lines.size} lines …\n\n", "… последние $tailCount из ${lines.size} строк …\n\n") + tail.joinToString("\n")
        } else {
            tail.joinToString("\n")
        }
    }

internal fun MainActivity.shareCurrentLog() {
        val f = selectedLogFile
        if (f == null || !f.exists()) {
            Toast.makeText(this, tr("No active log", "Нет активного лога"), Toast.LENGTH_SHORT).show()
            return
        }
        val send = Intent(Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(Intent.EXTRA_STREAM, LogFileProvider.uriForLogFile(this@shareCurrentLog, f))
            putExtra(Intent.EXTRA_SUBJECT, "CyPort-Android log ${f.name}")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        startActivity(Intent.createChooser(send, tr("Send log ${f.name}", "Отправить лог ${f.name}")))
    }

internal fun MainActivity.exportCurrentLog() {
        val f = selectedLogFile
        if (f == null || !f.exists()) {
            Toast.makeText(this, tr("No active log", "Нет активного лога"), Toast.LENGTH_SHORT).show()
            return
        }
        startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "text/plain"
            putExtra(Intent.EXTRA_TITLE, f.name)
        }, MainActivity.REQ_EXPORT_LOG)
    }

internal fun MainActivity.chooseLogDialog() {
        val logs = allLogFiles()
        if (logs.isEmpty()) {
            Toast.makeText(this, tr("No logs", "Логи отсутствуют"), Toast.LENGTH_SHORT).show()
            return
        }
        AlertDialog.Builder(this)
            .setTitle(tr("Choose a log file", "Выберите лог-файл"))
            .setItems(logs.map { "${it.name} (${it.length() / 1024} KB)" }.toTypedArray()) { _, which ->
                selectedLogFile = logs[which]
                loadLatestOrSelectedLog(forceLatest = false)
            }
            .show()
    }

internal fun MainActivity.copyTailToClipboard() {
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        cm.setPrimaryClip(ClipData.newPlainText("CyPort-Android Log", logPreviewText.text))
        Toast.makeText(this, tr("Log tail copied", "Хвост лога скопирован"), Toast.LENGTH_SHORT).show()
    }
