package com.spatialvirtualizer

import android.content.res.AssetManager

/**
 * JNI bridge to the native spatial FLAC engine (`SpatialFlacEngine.cpp`).
 *
 * Threading: every function is safe to call from the main thread. Work
 * that runs on the audio/decode threads is contained in the native code.
 * All functions no-op (or return neutral defaults) before [nativeInit]
 * has succeeded or after [nativeRelease].
 */
object NativeBridge {
    init {
        System.loadLibrary("spatialaudio")
    }

    /** Loads the bundled HRTF impulse responses from `assets/hrtf/`. */
    external fun nativeInit(assetManager: AssetManager): Boolean

    /**
     * Opens a FLAC stream from [fd]. Ownership of the descriptor is
     * transferred to the native side, which closes it in all outcomes
     * (success or failure) — the caller must not close it afterwards.
     * Decoding starts immediately; playback starts paused at frame 0.
     */
    external fun nativeLoadFile(fd: Int): Boolean

    external fun nativePlay()
    external fun nativePause()

    /** Pause and rewind to the first frame. */
    external fun nativeStop()

    external fun nativeSeekToFrame(frame: Long)

    /**
     * Master output gain, clamped natively to [0, 1]. The engine
     * defaults to a 0.22 trim (the 11-speaker mix sums ~+10..16 dB)
     * and hard-bounds peaks with a soft limiter.
     */
    external fun nativeSetGain(gain: Float)

    /** Frames consumed by the audio callback so far. */
    external fun nativeGetPositionFrames(): Long

    /** Total PCM frames in the stream, or 0 when unknown. */
    external fun nativeGetDurationFrames(): Long

    external fun nativeGetChannels(): Int
    external fun nativeGetSampleRate(): Int

    /** Human-readable routing, e.g. "5.1 -> 7.1.4". */
    external fun nativeGetLayoutName(): String

    external fun nativeIsPlaying(): Boolean
    external fun nativeIsFinished(): Boolean

    /** Oboe callback overruns (audible dropouts) on the current stream. */
    external fun nativeGetXRunCount(): Int

    /** Stops playback, joins the decode thread and frees the engine. */
    external fun nativeRelease()
}
