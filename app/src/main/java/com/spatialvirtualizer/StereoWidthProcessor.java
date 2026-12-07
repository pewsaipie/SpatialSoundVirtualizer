package com.spatialvirtualizer;

/**
 * Conservative mid/side width stage for the first capture prototype.
 * This is a stereo effect, not a binaural/HRTF renderer or surround decoder.
 */
final class StereoWidthProcessor {
    private StereoWidthProcessor() { }

    static void process(short[] pcm, int sampleCount, int amountPercent) {
        // amount=0 is an exact bypass. Mono (L == R) remains mono at every setting.
        float sideGain = 1.0f + 0.45f * Math.max(0, Math.min(100, amountPercent)) / 100.0f;
        if (sideGain == 1.0f) return;
        int evenCount = sampleCount & ~1;
        for (int i = 0; i < evenCount; i += 2) {
            float left = pcm[i];
            float right = pcm[i + 1];
            float mid = (left + right) * 0.5f;
            float side = (left - right) * 0.5f * sideGain;
            float outLeft = mid + side;
            float outRight = mid - side;
            float peak = Math.max(Math.abs(outLeft), Math.abs(outRight));
            if (peak > Short.MAX_VALUE) {
                float scale = Short.MAX_VALUE / peak;
                outLeft *= scale;
                outRight *= scale;
            }
            pcm[i] = (short) outLeft;
            pcm[i + 1] = (short) outRight;
        }
    }
    }
}
