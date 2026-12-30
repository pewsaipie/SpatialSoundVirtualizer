package com.spatialvirtualizer

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.view.Gravity
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.result.contract.ActivityResultContracts
import java.util.Locale

/**
 * Local FLAC player UI.
 *
 * Files are picked with the Storage Access Framework (no storage
 * permission needed), their [android.os.ParcelFileDescriptor] is
 * detached and handed to the native engine, which decodes with
 * dr_flac, upmixes to a virtual 7.1.4 layout and binauralises it
 * through the bundled HRTF set before writing to Oboe.
 */
class MainActivity : ComponentActivity() {

    private val handler = Handler(Looper.getMainLooper())
    private var engineReady = false
    private var scrubbing = false
    private var hasTrack = false
    private var baseFormatInfo = ""

    private lateinit var trackInfo: TextView
    private lateinit var formatInfo: TextView
    private lateinit var currentTime: TextView
    private lateinit var totalTime: TextView
    private lateinit var seekBar: SeekBar
    private lateinit var playPauseButton: Button
    private lateinit var status: TextView

    private val pickFlac = registerForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri: Uri? ->
        if (uri != null) loadUri(uri)
    }

    private val poller = object : Runnable {
        override fun run() {
            refreshTransport()
            handler.postDelayed(this, POLL_MS)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        buildScreen()
        engineReady = try {
            NativeBridge.nativeInit(assets)
        } catch (t: Throwable) {
            false
        }
        if (!engineReady) {
            setStatus("Native audio engine failed to start on this device.")
        } else {
            setStatus("Open a .flac file to start listening.")
        }
        handler.post(poller)
    }

    override fun onDestroy() {
        handler.removeCallbacks(poller)
        if (engineReady) {
            NativeBridge.nativeRelease()
            engineReady = false
        }
        super.onDestroy()
    }

    // ------------------------------------------------------------------ UI

    private fun buildScreen() {
        val pad = dp(24)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, dp(34), pad, pad)
            gravity = Gravity.TOP
            setBackgroundColor(0xFFF5F5F7.toInt())
        }

        val title = TextView(this).apply {
            text = "Spatial Sound"
            textSize = 30f
            setTextColor(0xFF16161A.toInt())
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        }
        root.addView(title)

        val subtitle = TextView(this).apply {
            text = "Local FLAC player with binaural 7.1.4 spatial audio"
            textSize = 16f
            setTextColor(0xFF55555D.toInt())
        }
        subtitle.setPadding(0, dp(6), 0, dp(22))
        root.addView(subtitle)

        val openButton = Button(this).apply {
            text = "Open FLAC file"
            setOnClickListener { pickFlac.launch(FLAC_MIME_TYPES) }
        }
        root.addView(openButton, matchWrap())

        trackInfo = TextView(this).apply {
            text = "No file loaded"
            textSize = 17f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setTextColor(0xFF16161A.toInt())
        }
        trackInfo.setPadding(0, dp(18), 0, 0)
        root.addView(trackInfo)

        formatInfo = TextView(this).apply {
            text = "—"
            textSize = 14f
            setTextColor(0xFF55555D.toInt())
        }
        root.addView(formatInfo)

        val timeRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        currentTime = TextView(this).apply {
            text = "0:00"
            textSize = 13f
            setTextColor(0xFF55555D.toInt())
        }
        totalTime = TextView(this).apply {
            text = "0:00"
            textSize = 13f
            setTextColor(0xFF55555D.toInt())
        }
        timeRow.addView(currentTime)
        val spacer = android.view.View(this).apply {
            layoutParams = LinearLayout.LayoutParams(0, 1, 1f)
        }
        timeRow.addView(spacer)
        timeRow.addView(totalTime)
        timeRow.setPadding(0, dp(14), 0, 0)
        root.addView(timeRow)

        seekBar = SeekBar(this).apply {
            max = 0
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onStartTrackingTouch(seekBar: SeekBar) {
                    scrubbing = true
                }

                override fun onProgressChanged(
                    seekBar: SeekBar, progress: Int, fromUser: Boolean
                ) {
                    if (fromUser && engineReady) {
                        val rate = NativeBridge.nativeGetSampleRate()
                        if (rate > 0) {
                            currentTime.text = formatTime(progress.toLong())
                        }
                    }
                }

                override fun onStopTrackingTouch(seekBar: SeekBar) {
                    scrubbing = false
                    if (engineReady) {
                        val rate = NativeBridge.nativeGetSampleRate()
                        if (rate > 0) {
                            NativeBridge.nativeSeekToFrame(
                                seekBar.progress.toLong() * rate
                            )
                        }
                    }
                }
            })
        }
        root.addView(seekBar, matchWrap())

        val controls = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
        }
        playPauseButton = Button(this).apply {
            text = "Play"
            setOnClickListener { togglePlayPause() }
        }
        val stopButton = Button(this).apply {
            text = "Stop"
            setOnClickListener {
                if (engineReady && hasTrack) {
                    NativeBridge.nativeStop()
                    setStatus("Stopped")
                }
            }
        }
        val playParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        playParams.rightMargin = dp(8)
        controls.addView(playPauseButton, playParams)
        controls.addView(
            stopButton,
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        )
        controls.setPadding(0, dp(8), 0, dp(16))
        root.addView(controls)

        val volumeLabel = TextView(this).apply {
            text = "Volume"
            textSize = 14f
            setTextColor(0xFF55555D.toInt())
        }
        root.addView(volumeLabel)

        val volumeBar = SeekBar(this).apply {
            max = 100
            // Engine default trim is 0.22 (11-speaker summation runs
            // ~+10..16 dB hot); slider maps 0..1.0 onto that gain.
            progress = 22
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onStartTrackingTouch(seekBar: SeekBar) {}
                override fun onProgressChanged(
                    seekBar: SeekBar, progress: Int, fromUser: Boolean
                ) {
                    if (fromUser && engineReady) {
                        NativeBridge.nativeSetGain(progress / 100f)
                    }
                }

                override fun onStopTrackingTouch(seekBar: SeekBar) {}
            })
        }
        root.addView(volumeBar, matchWrap())

        status = TextView(this).apply {
            textSize = 14f
            setTextColor(0xFF185C37.toInt())
        }
        status.setPadding(0, dp(16), 0, 0)
        root.addView(status)

        val note = TextView(this).apply {
            text = "Files are read directly from where you pick them — nothing " +
                "is copied and no storage permission is needed. Stereo files " +
                "are upmixed to a virtual 7.1.4 speaker layout; 5.1/7.1 files " +
                "keep their discrete bed. Headphones recommended."
            textSize = 13f
            setTextColor(0xFF55555D.toInt())
        }
        note.setPadding(0, dp(14), 0, 0)
        root.addView(note)

        val scroll = ScrollView(this)
        scroll.addView(root)
        setContentView(scroll)
    }

    // ------------------------------------------------------------- playback

    private fun loadUri(uri: Uri) {
        if (!engineReady) {
            setStatus("Native audio engine is not available.")
            return
        }
        try {
            contentResolver.takePersistableUriPermission(
                uri, Intent.FLAG_GRANT_READ_URI_PERMISSION
            )
        } catch (ignored: SecurityException) {
            // Some providers do not offer persistable grants; the file
            // still plays for this session.
        }
        val name = queryDisplayName(uri) ?: uri.lastPathSegment ?: "audio file"
        val pfd = contentResolver.openFileDescriptor(uri, "r")
        if (pfd == null) {
            setStatus("Could not open the selected file.")
            return
        }
        // detachFd() transfers ownership to the native engine, which
        // closes the descriptor in all outcomes.
        val ok = pfd.use { NativeBridge.nativeLoadFile(it.detachFd()) }
        if (!ok) {
            hasTrack = false
            trackInfo.text = "No file loaded"
            baseFormatInfo = ""
            formatInfo.text = "—"
            setStatus("Could not decode that file. Choose a .flac file.")
            return
        }
        hasTrack = true
        trackInfo.text = name
        baseFormatInfo = String.format(
            Locale.US,
            "%s · %d channels · %d Hz",
            NativeBridge.nativeGetLayoutName(),
            NativeBridge.nativeGetChannels(),
            NativeBridge.nativeGetSampleRate()
        )
        formatInfo.text = baseFormatInfo
        seekBar.max = durationSeconds().toInt().coerceAtLeast(0)
        seekBar.progress = 0
        NativeBridge.nativePlay()
        setStatus("Playing")
        refreshTransport()
    }

    private fun togglePlayPause() {
        if (!engineReady || !hasTrack) return
        if (NativeBridge.nativeIsPlaying()) {
            NativeBridge.nativePause()
            setStatus("Paused")
        } else {
            NativeBridge.nativePlay()
            setStatus("Playing")
        }
        refreshTransport()
    }

    private fun refreshTransport() {
        if (!engineReady) return
        playPauseButton.text = when {
            !hasTrack -> "Play"
            NativeBridge.nativeIsPlaying() -> "Pause"
            NativeBridge.nativeIsFinished() -> "Play again"
            else -> "Play"
        }
        if (!hasTrack) return

        val xruns = NativeBridge.nativeGetXRunCount()
        formatInfo.text =
            if (xruns > 0) "$baseFormatInfo · xruns $xruns" else baseFormatInfo

        val rate = NativeBridge.nativeGetSampleRate()
        val duration = NativeBridge.nativeGetDurationFrames()
        if (duration > 0 && rate > 0) {
            seekBar.max = (duration / rate).toInt()
            totalTime.text = formatTime(duration / rate)
        }
        if (!scrubbing && rate > 0) {
            val positionSeconds = NativeBridge.nativeGetPositionFrames() / rate
            seekBar.progress = positionSeconds.toInt()
                .coerceIn(0, seekBar.max)
            currentTime.text = formatTime(positionSeconds)
        }
        if (NativeBridge.nativeIsFinished()) {
            setStatus("Finished")
        }
    }

    private fun durationSeconds(): Long {
        val rate = NativeBridge.nativeGetSampleRate()
        val duration = NativeBridge.nativeGetDurationFrames()
        return if (rate > 0) duration / rate else 0
    }

    // --------------------------------------------------------------- helpers

    private fun queryDisplayName(uri: Uri): String? {
        return try {
            contentResolver.query(
                uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null
            )?.use { cursor ->
                if (cursor.moveToFirst()) {
                    cursor.getString(0)
                } else {
                    null
                }
            }
        } catch (e: Exception) {
            null
        }
    }

    private fun formatTime(totalSeconds: Long): String {
        val safe = totalSeconds.coerceAtLeast(0)
        val minutes = safe / 60
        val seconds = safe % 60
        return String.format(Locale.US, "%d:%02d", minutes, seconds)
    }

    private fun setStatus(text: String) {
        if (::status.isInitialized) status.text = text
    }

    private fun dp(value: Int): Int =
        (value * resources.displayMetrics.density + 0.5f).toInt()

    private fun matchWrap(): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        )

    companion object {
        private const val POLL_MS = 250L

        // Providers disagree on the exact FLAC MIME type (some report
        // application/octet-stream), so fall back to */* as the picker
        // filter and let the native decoder be the final judge.
        private val FLAC_MIME_TYPES = arrayOf("audio/flac", "audio/x-flac", "*/*")
    }
}
