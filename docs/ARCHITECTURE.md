# Architecture: local spatial audio engine (FLAC + compressed)

This document records the pivot from the system output-effect prototype
(session-0 `Equalizer`/`Virtualizer`, see `docs/PRODUCT_DESIGN.md`) to a
dedicated local player: **Storage Access Framework file → decode
(`dr_flac` for FLAC, Android `MediaCodec` for everything else —
MP3/AAC/M4A/Opus/WebM) → adaptive upmix to a virtual 7.1.4 layout →
`HrtfBank`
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
    assets/hrtf/                     11 measured SADIE II HRTF WAVs (see below)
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
      GeneratedRoomAmbience.h        generated room reflections (sides/rears/heights)
      PeakLimiter.h                  look-ahead stereo bus limiter
      dr_flac.h  dr_wav.h            vendored single-header decoders (dr_libs)
      kiss_fft.{c,h} kiss_fftr.{c,h} vendored KissFFT (+ _kiss_fft_guts.h, kiss_fft_log.h)
      NOTICE                         third-party licences
scripts/extract-measured-hrir.py     extracts assets/hrtf/*.wav from SADIE II SOFA
scripts/generate-hrtf.py             legacy v3 synthetic HRIR generator (fallback)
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

decode thread ──drflac/MediaCodec──▶ Resampler(file Hz → native stream Hz)──▶ SpscRingBuffer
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
  L/R untouched; the synthesised centre is a 0.70×M anchor (fills
  the measured FL+FR summation dip near 1.3 kHz); no synthetic LFE. A 4-band analysis (300 Hz / 1.2 kHz / 4 kHz splits)
  estimates per-band diffuseness from interchannel correlation and
  level balance: direct sound (correlated or hard-panned, diffuse
  ≈ 0) is held near the fronts (steer floor 0.60), while
  decorrelated, level-balanced ambience (diffuse ≈ 1) opens the
  surrounds/heights (steer to 1.30, presence-band side gain to
  1.30×). On top, a generated room layer (`GeneratedRoomAmbience.h`):
  each front (25% crossfeed) excites its own half of a damped
  feedback-comb/allpass network (250 Hz–5 kHz band-limited) feeding
  sides/rears/heights — the
  "room" real binaural renderers add, present even when the mix is
  narrow. Host bench with the measured HRIRs (v9): derived-energy
  fraction 0.35 on decorrelated noise / 0.18 on dense chorus
  (centred-stack material), presence-band IACC down
  (0.98→0.83 dense chorus, 0.91→0.63 verse), per-ear band-power
  deviation vs dry ≤~3 dB on music signals (the measured-HRTF
  character; centred-sum dip <1 dB after asset EQ), loudness within
  ~0.3 dB on verse / −1.4 dB on dense chorus at the fixed trim,
  transient envelope correlation ≥0.90; the conditioner still
  band-shapes/decorrelates derived channels and gates them with the
  Surround ON/OFF mix, as does the room layer (the centre fill is
  deliberately not gated — see SurroundConditioner.h). Native
  toggle state is read back into the UI status line.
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
| Decode | `dr_flac` / `MediaCodec` reads → resample → ring-buffer writes; executes seeks | Yes (its own chunk buffers) |
| Oboe callback | Ring reads, upmix, channel conditioning, `HrtfBank`, staging copy | **No** |

Seeks cross threads through atomics: the control thread publishes a
target frame + reset flag; the decode thread performs the decoder
seek and drains the ring; the callback resets convolver tails/staging
and re-bases the position counter. At most one stale block can slip
through mid-seek (accepted Phase-1 behaviour).

## Bundled HRTFs (`assets/hrtf/`)

Eleven stereo 16-bit WAVs, 512 frames @ 48 kHz: **measured** SADIE II
HRIRs (subject D2, KEMAR head+torso, University of York; Apache-2.0 —
see `assets/hrtf/NOTICE`), extracted by
`scripts/extract-measured-hrir.py`. Every speaker — fronts included —
carries real pinna spectral cues and frequency-dependent ILD (fronts
±30°: ILD 15–22 dB @ 8 kHz; sides ±90°: 34–39 dB), the cues that
externalise sound beyond the head. Calibration keeps the measured
staging sane: per-pair energy matching to the v3 synthetic staging
(the balance the upmix gains/limiter were tuned around), plus a
smooth (±4 dB, 1/3-octave) centred-sum EQ on FL/FR/C flattening the
~9 dB measured-ITD summation dip near 1.3 kHz. (The v3 synthetic set
— flat delay-only fronts — was transparent but collapsed direct
sound inside the head; v1 noise bursts hissed, v2 darkened fronts
above ~4 kHz. `scripts/generate-hrtf.py` remains as the fallback
generator.) The engine resamples the IRs to the stream rate at load
time; if an asset is missing, that speaker falls back to a dry
identity tap.

## Phase-1 limitations / follow-ups

- The Oboe stream opens at the device-native rate and the decode thread
  resamples file→stream with a 256-tap Kaiser polyphase sinc (`Resampler.h`,
  phase-interpolated; measured alias rejection −113 dB — a 32-tap
  version managed only −17 dB and audibly aliased HF content into grain).
  Forcing the file rate on exclusive/direct paths caused wrong-speed
  playback on hardware with a different native rate.
- HRTF IRs are single-partition (≤512 taps ≈ 10.7 ms @ 48 kHz) — fine
  for direct-path HRIRs, not for long room responses.
- Gain staging (loudness parity): the engine applies a fixed 0.52
  trim with the measured HRIRs (no user volume control: demanding
  more gain only drives limiting harder, which read as grain at
  high volume). Host bench loudness vs the dry file: verse-like
  program +0.3 dB, wide program +1.7 dB, dense chorus −1.4 dB —
  content-dependent spread is inherent to measured binaural sums
  (Atmos manages it with loudness normalisation; not yet done
  here). Overshoots are caught by a look-ahead peak limiter
  (`PeakLimiter.h`: 256-sample look-ahead, stereo-linked gain,
  ceiling 0.90, ~1 ms attack / ~120 ms release) in the callback —
  unity gain below the ceiling; on sustained dense material it
  rides ≤~1.6 dB of gain reduction occasionally (bench: 0% of
  samples on chorus/wide, ~15% on a sustained-chord verse test).
  No LUFS normalisation yet.
- Callback xruns (dropouts from CPU overruns or route clock drift)
  surface in the UI format line as `xruns N` for on-device diagnosis.
- Compressed sources (v10): FLAC keeps the bit-identical `dr_flac`
  path. Everything else (MP3, AAC/M4A, Opus/WebM, WAV) decodes via
  NDK `MediaExtractor`/`MediaCodec` into the same float-PCM ring
  pipeline (output-format-aware: float or 16-bit PCM both handled).
  Container choice is a 16-byte magic sniff (`LossyProfile.h`:
  fLaC/ID3+frame-sync/ADTS/ftyp/EBML); non-seekable fds that can't
  be peeked fall back to the FLAC attempt exactly as before.
  Seeks recreate the decoder (flush can lose codec-specific data).
  Lossy material gets a codec-aware dose: the diffuseness steer and
  the generated-room wet scale by bitrate tier (≥192 kbps 0.85,
  ≥128 kbps 0.75, lower 0.65, unknown 0.80; FLAC 1.0 untouched) so
  decorrelation/room diffusion doesn't smear pre-echo and joint-
  stereo artifacts across channels. Front bed and discrete
  channels are never dose-scaled. MP3 bitrate is estimated from
  the first frame header when the track format omits it.
- Playback stops with the activity (no foreground service / media
  notification yet); rotation releases the engine.
- Seek position display can drift by a few blocks around the seek
  handshake; audio output is unaffected.
- Not yet built on a device in this environment: validate the APK,
  SAF edge cases (providers reporting `application/octet-stream`,
  non-seekable streams), and Bluetooth/USB routes on hardware.
