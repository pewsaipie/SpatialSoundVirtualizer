# Architecture: local FLAC spatial audio engine

This document records the pivot from the system output-effect prototype
(session-0 `Equalizer`/`Virtualizer`, see `docs/PRODUCT_DESIGN.md`) to a
dedicated local player: **Storage Access Framework file → `dr_flac`
decode → adaptive upmix to a virtual 7.1.4 layout → `HrtfBank`
binaural convolution → Oboe output**. The app no longer processes other
apps' audio; it plays files the user picks, with a from-scratch
"HRTF spatialiser" in native code.

## Audit of the pre-pivot tree

| Path | Verdict | Notes |
| --- | --- | --- |
| `OutputEffectService.java` | **Deleted** | Session-0 output-mix effects are deprecated on Android and were the thing being pivoted away from. |
| `MainActivity.java` | **Rewritten as Kotlin** (`MainActivity.kt`) | Programmatic-view style kept; preset buttons replaced by SAF picker + transport controls. |
| `app/build.gradle`, root `build.gradle` | **Modified** | Kotlin plugin, `prefab = true`, Oboe 1.9.0, `activity-ktx`, pinned NDK 27.0.12077973 + CMake 3.22.1. |
| `AndroidManifest.xml` | **Modified** | Service and its foreground-service/audio permissions removed; no permissions remain (SAF needs none). |
| `dsp-core/` (C++17 `openatmos`) | **Kept, desktop only** | Still built/tested by `openatmos-dsp.yml` and used by `desktop-cli`. The Android engine mirrors its speaker indices and stereo-upmix coefficients but is self-contained per the target spec, so the APK does not link it. |
| `tests/`, `desktop-cli/` | **Kept unchanged** | Desktop WAV testbench remains the offline render path. |
| `CMakeLists.txt` (root) | **Kept unchanged** | Desktop project; the app has its own `app/src/main/cpp/CMakeLists.txt`. |
| `scripts/download-hrtf.sh` | **Kept** | Still the way to fetch the MIT KEMAR SOFA for the desktop core. |
| `.github/workflows/openatmos-dsp.yml` | **Unchanged** | Desktop CI unaffected. |
| `.github/workflows/android-build.yml` | **Modified** | Also installs CMake + pinned NDK for the native build. |
| `AGENTS.md` / `CLAUDE.md` | **Kept, now also governing the app engine** | The real-time contract (prepare-time allocation, zero-alloc callback, atomics) is exactly the model `HrtfBank`/callback follow. |
| `docs/PRODUCT_DESIGN.md` | **Kept, marked superseded** | Historical record of the output-effect approach. |

## File tree after the pivot

```text
app/
  build.gradle                       Kotlin + Prefab + Oboe 1.9.0 + CMake/NDK pins
  src/main/
    AndroidManifest.xml              MainActivity only; no permissions
    assets/hrtf/                     11 synthetic HRTF WAVs (see below)
      fl.wav fr.wav c.wav
      sl.wav sr.wav rl.wav rr.wav
      tfl.wav tfr.wav trl.wav trr.wav
    java/com/spatialvirtualizer/
      MainActivity.kt                SAF picker, transport, seek/volume UI
      NativeBridge.kt                JNI facade (external funs)
    cpp/
      CMakeLists.txt                 oboe::oboe (Prefab) + kissfft + spatialaudio
      SpatialFlacEngine.h/.cpp       engine, decode thread, Oboe callback, JNI
      HrtfBank.h/.cpp                11-speaker overlap-add fast convolution
      SpeakerLayout.h                12-ch layout, detection, upmix matrices
      RingBuffer.h                   lock-free SPSC float FIFO
      Resampler.h                    polyphase sinc SRC (file rate -> native stream rate)
      SurroundConditioner.h          derived-channel decorrelation + band shaping
      SteeredUpmixer.h               diffuseness-steered stereo upmix
      GeneratedRoomAmbience.h        generated room reflections (rears/heights)
      PeakLimiter.h                  look-ahead stereo bus limiter
      dr_flac.h  dr_wav.h            vendored single-header decoders (dr_libs)
      kiss_fft.{c,h} kiss_fftr.{c,h} vendored KissFFT (+ _kiss_fft_guts.h, kiss_fft_log.h)
      NOTICE                         third-party licences
scripts/generate-hrtf.py             regenerates assets/hrtf/*.wav deterministically
dsp-core/  desktop-cli/  tests/      unchanged desktop core + testbench
docs/ARCHITECTURE.md                 this file
```

## Pipeline

```text
OpenDocument picker (audio/flac, audio/x-flac, */*)
  → ParcelFileDescriptor.detachFd()
  → JNI nativeLoadFile(fd)                     [fd ownership transfers to C++]
  → fdopen + drflac_open(read/seek/tell on FILE*)
  -> pFlac->channels / sampleRate select layout (1/2/6/8 ch, else stereo fold)

decode thread ──drflac──▶ Resampler(file Hz → native stream Hz)──▶ SpscRingBuffer
Oboe callback ──▶ staging FIFO ──▶ 512-frame blocks ──▶ upmixBlock ──▶ SurroundConditioner ──▶ HrtfBank
HrtfBank: 11× forward FFT + multiply-accumulate (pre-scaled HRTF spectra)
          + 2× inverse FFT + overlap-add; LFE added dry to both ears
        ──▶ stereo float32 ──▶ Oboe output stream (LowLatency, Exclusive)
```

### Adaptive layout / upmixing (`SpeakerLayout.h`)

Virtual layout (indices match `openatmos::Speaker`):
`FL FR C LFE SL SR RL RR TFL TFR TRL TRR`, heights at ±30°/±150° azimuth,
+45° elevation.

- **Stereo 2.0:** diffuseness-steered upmix (`SteeredUpmixer.h`) —
  the strategy commercial upmixers use. FL/FR always carry the dry
  L/R untouched; the synthesised centre is a gentle 0.25×M anchor; no
  synthetic LFE. A 4-band analysis (300 Hz / 1.2 kHz / 4 kHz splits)
  estimates per-band diffuseness from interchannel correlation and
  level balance: direct sound (correlated or hard-panned, diffuse
  ≈ 0) is held near the fronts (steer floor 0.45), while
  decorrelated, level-balanced ambience (diffuse ≈ 1) opens the
  surrounds/heights (steer to 1.30, presence-band side gain to
  1.30×). On top, a generated room layer (`GeneratedRoomAmbience.h`):
  the mono front sum excites a damped feedback-comb/allpass network
  (250 Hz–5 kHz band-limited) feeding only rears/heights — the
  "room" real binaural renderers add, present even when the mix is
  narrow. Bench vs the old fixed mix: derived energy ×3–5
  (derived-energy fraction 0.30–0.37 on diffuse/dense material),
  presence-band interaural correlation 0.43→0.34, per-ear band-power
  deviation vs dry ≤1.4 dB, loudness parity within ±0.6 dB,
  transient envelope correlation unchanged; the conditioner still
  band-shapes/decorrelates derived channels, and both layers share
  the Surround ON/OFF mix (native state read back into the UI).
  Mono/exotic counts fold to the fixed Mid/Side upmix.
- **5.1:** discrete FL/FR/C/LFE/SL/SR map 1:1; RL/RR derived at 0.30×
  from SL/SR; heights derived from fronts + centre.
- **7.1:** full discrete bed; heights derived similarly.
- **LFE always bypasses the HRTF** and is added equally to both ears.
- **Derived-channel conditioning** (`SurroundConditioner.h`): every
  derived channel is band-shaped with 2nd-order RBJ biquads (sides
  350 Hz-9 kHz, rears 400 Hz-5.5 kHz, heights 900 Hz-7/6 kHz — bass
  and extreme HF stay in the front bed) and decorrelated with short
  per-channel Schroeder allpasses (1.4-3.5 ms; peak cross-correlation
  of identical sibling feeds ≈ 0.28, was 1.0). Full-band coherent
  copies were what made earlier builds sound grainy and
  front-anchored while degrading the dry recording; shaped ambience
  around an untouched front bed is the fix. Discrete bed channels are
  never conditioned. A mix factor (UI **Surround ON/OFF** toggle)
  scales all derived channels — Off leaves fronts only, a transparent
  A/B against the dry file.

### `HrtfBank` fast convolution

- `BLOCK_SIZE = 512`, `FFT_SIZE = 1024`, half-spectrum 513 bins (`kiss_fftr`).
- IRs are truncated/padded to 512 taps (single partition covers the whole
  response), windowed-sinc resampled to the stream rate when needed
  (Kaiser β 8.6, anti-aliased when downsampling, DC-normalised per tap;
  the linear interpolation used before aliased audibly grainy whenever
  the device rate differed from the 48 kHz asset rate), and their
  spectra pre-scaled by `1/1024` to cancel KissFFT's unscaled inverse.
- Per block: zero-pad → forward FFT per speaker → accumulate into
  `sumFreqL/sumFreqR` → **2 inverse FFTs total** → add 512-sample overlap
  tail → add LFE. All buffers are allocated in `prepare()`; `processBlock()`
  is zero-allocation with bounded loops, per `AGENTS.md`.
- Host-verified against a naive time-domain convolution (max err ~2e-6).

### Threading

| Thread | Work | May allocate? |
| --- | --- | --- |
| Main (Kotlin) | Picker, UI, JNI control calls | Yes |
| Decode | `dr_flac` reads → resample → ring-buffer writes; executes seeks | Yes (its own chunk buffers) |
| Oboe callback | Ring reads, upmix, channel conditioning, `HrtfBank`, staging copy | **No** |

Seeks cross threads through atomics: the control thread publishes a
target frame + reset flag; the decode thread performs the `dr_flac`
seek and drains the ring; the callback resets convolver tails/staging
and re-bases the position counter. At most one stale block can slip
through mid-seek (accepted Phase-1 behaviour).

## Bundled HRTFs (`assets/hrtf/`)

Eleven stereo 16-bit WAVs, 512 frames @ 48 kHz, generated by
`scripts/generate-hrtf.py` as *clean* synthetic HRIRs (v3,
transparency-first): the front speakers (FL/FR/C) are pure
fractional-delay kernels — flat magnitude (≤0.01 dB ripple) with only
the Woodworth ITD applied (side speakers measure ±0.656 ms, the
physical maximum), so the front image passes tonally untouched;
sides/rears keep the ipsilateral ear delay-only and shape only the
contralateral ear (2-pole head-shadow lowpass + level staging);
heights add a gentle wide pinna notch that rises with elevation.
Every ear is renormalised to an exact intended DC gain with a silent
tail fade. (v1 used random noise bursts, which audibly grain/
hiss-smear the signal — do not reintroduce them; v2 rolled the front
ears off from ~4 kHz and audibly darkened the dry recording.) They are
still placeholders with correct geometry,
**not measurements**. Drop in measured MIT KEMAR / SADIE II impulse
responses under the same filenames to upgrade quality; the engine
resamples them to the stream rate at load time. If an asset is
missing, that speaker falls back to a dry identity tap.

## Phase-1 limitations / follow-ups

- The Oboe stream opens at the device-native rate and the decode thread
  resamples file→stream with a 256-tap Kaiser polyphase sinc (`Resampler.h`,
  phase-interpolated; measured alias rejection −113 dB — a 32-tap
  version managed only −17 dB and audibly aliased HF content into grain).
  Forcing the file rate on exclusive/direct paths caused wrong-speed
  playback on hardware with a different native rate.
- HRTF IRs are single-partition (≤512 taps ≈ 10.7 ms @ 48 kHz) — fine
  for direct-path HRIRs, not for long room responses.
- Gain staging (loudness parity): at unity trim the binaural sum
  measures +3.7 dB (wide stereo) to +6.8 dB (mono-bass program)
  relative to the dry file, so the engine applies a fixed 0.48 trim
  (no user volume control: demanding more gain only drove limiting
  harder, which read as grain at high volume), landing typical
  material within ~0.5 dB of the original at the same system volume.
  Rare overshoots are caught by a look-ahead peak limiter
  (`PeakLimiter.h`: 256-sample look-ahead, stereo-linked gain,
  ceiling 0.90, ~1 ms attack / ~120 ms release) in the callback —
  bit-transparent below the ceiling, so dynamics are untouched.
  No LUFS normalisation yet.
- Callback xruns (dropouts from CPU overruns or route clock drift)
  surface in the UI format line as `xruns N` for on-device diagnosis.
- Playback stops with the activity (no foreground service / media
  notification yet); rotation releases the engine.
- Seek position display can drift by a few blocks around the seek
  handshake; audio output is unaffected.
- Not yet built on a device in this environment: validate the APK,
  SAF edge cases (providers reporting `application/octet-stream`,
  non-seekable streams), and Bluetooth/USB routes on hardware.
