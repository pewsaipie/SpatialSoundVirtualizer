# Product and Technical Design

> **Superseded.** The Android app pivoted from the session-0 output-effect
> approach described below to a dedicated local FLAC player with a native
> C++ HRTF engine (Oboe + dr_flac + KissFFT). See
> [`ARCHITECTURE.md`](ARCHITECTURE.md). This document is kept as the
> historical record of the output-effect prototype.

## Product goal

Build a low-friction Android sound-effects app with four listener presets: **Movie, Music, Voice, Bass**. The app should process the original playback path—no audio loopback/replay, no user-tunable DSP controls, no microphone input, and no screen-sharing capture prompt.

A typical app cannot reproduce Dolby Atmos' object-based rendering ecosystem just by applying an EQ. Atmos content can include channel beds, audio objects and positional metadata; an EQ preset changes tonal balance, while virtualization is an effect whose results depend on the phone's audio effect implementation and the connected output. The achievable goal here is a good, device-tested set of presets, not a claim of licensed Atmos decoding or guaranteed parity.

## Chosen implementation path: output-mix AudioEffect

The current implementation applies Android platform `Equalizer`, `BassBoost`, and `Virtualizer` effects to audio session `0`, the global output mix. Unlike `AudioPlaybackCapture`, this does not capture and replay a second stream; when the OEM audio engine supports global effects, the existing system mix is processed in place. The app exposes only four presets and an Off action.

This is an intentional best-effort legacy integration:

- Android documents global output-mix insert effects via session `0` as **deprecated**. It may still work on some OEM builds but is not a portable guarantee.
- Effects can be unsupported, disabled, or already controlled by another effect or the system. The service checks control and reports unavailable/errors; it must not start a capture/replay fallback.
- The path applies to the output mix rather than just one app; depending on the OEM, it may affect more than YouTube Music/Spotify (potentially other system playback too).
- It has to be verified on the exact Nothing Phone model, Android build, and output route. No device was attached to this workspace, so real playback support remains unconfirmed.
- A normal APK cannot install its own vendor audio HAL/DSP or override Android restrictions. If session `0` is unsupported on the target, truly reliable global processing requires OEM/system integration, a cooperating player app, or device-specific privileged/root deployment.

## Preset design

| Preset | Current profile intention | Effect stages |
|---|---|---|
| Movie | Gentle low/high lift, light bass support, moderate virtualization when available | Equalizer + optional BassBoost + optional Virtualizer |
| Music | Subtle broad tonal contour and mild virtualization | Equalizer + optional Virtualizer |
| Voice | Reduce low-end rumble; gently emphasize speech presence | Equalizer |
| Bass | Stronger but bounded low-frequency lift; reduce upper range modestly | Equalizer + optional BassBoost |

The equalizer adapts to the number and center frequencies of bands exposed by the device and clamps gains to the hardware's advertised band range. Bass and virtualizer stages are optional and enabled only where the OEM effect library exposes them. Preset values are initial engineering choices and need listening, clipping, and output-route tests; they are not calibrated to a specific headphone.

## Why the previous capture approach was removed

Android `AudioPlaybackCapture` is a user-consented **copy** of eligible playback, not an insert point that replaces the source. A replayed processed copy sounds doubled alongside the original, and apps can disallow capture. The prior prototype therefore could not meet the no-doubling requirement. The present implementation has removed `MediaProjection`, `AudioRecord`, playback-capture permissions, and the replay `AudioTrack` path entirely.

## Current app architecture

```text
Movie / Music / Voice / Bass selection
               ↓
Foreground preset service
               ↓
Android AudioEffect session 0 (global output mix)
     ├── Equalizer: interpolated, bounded preset curve
     ├── BassBoost: optional low-frequency support
     └── Virtualizer: optional platform virtualization
               ↓
Original device audio route (no captured/replayed duplicate)
```

The UI is intentionally limited to preset buttons, **Sound effects off**, and a concise device-support status. There is no capture screen, slider, equalizer panel, account, network access, or storage of audio.

## Validation and acceptance criteria

1. Build the debug APK with the GitHub Actions workflow.
2. Install on the exact Nothing Phone and select a preset while YouTube Music or Spotify plays.
3. Confirm **no second/replayed copy** is audible; confirm preset is audibly and consistently applied to original playback.
4. Test wired/USB/Bluetooth routes, preset changes during playback, stopping via app and notification, and app/system audio coexistence.
5. Confirm status is truthful when session-zero effect creation fails, another effect owns the engine, or an optional effect is missing.
6. Compare presets at matched loudness and check distortion/clipping, output safety, and listener preference.

If the output mix API is unsupported on the target Nothing firmware, don't bring back AudioPlaybackCapture as a workaround: it recreates the doubling problem. At that decision point, pursue an OEM/system effect or accept a scoped app-owned player.

## References

- [Android AudioEffect API](https://developer.android.com/reference/android/media/audiofx/AudioEffect) — per-session effects and current deprecation note for global output-mix insert effects.
- [Android Equalizer API](https://developer.android.com/reference/android/media/audiofx/Equalizer) — device-provided bands and preset controls.
- [Android Virtualizer API](https://developer.android.com/reference/android/media/audiofx/Virtualizer) — platform-defined virtualizer behavior and strength.
- [Android capture video/audio playback](https://developer.android.com/media/platform/av-capture) — why playback capture is a consented capture path with source-app restrictions, not an output-mix insert.
- [AOSP spatial audio architecture](https://source.android.com/docs/core/audio/spatial) — OEM/framework role in system spatializer support.
