# Product and Technical Design: Spatial Sound Virtualizer

**Status:** feasibility/design brief  
**Target deliverable:** installable Android APK  
**Initial audience:** Android phone users who want a spatial headphone experience without relying on a Dolby-branded phone feature.

## Decision in brief

**An APK can request a copy of some other apps' playback, but an ordinary APK cannot transparently replace every other app's output with a processed signal.** The distinction is not that DSP is beyond a common developer: DSP is implementable. The limitation is Android's capture/interception policy and audio routing, plus the source content and hardware path available to the app.

The user's capture-first requirement is now the prototype direction. Android 10+ `AudioPlaybackCapture` can deliver eligible playback to an app after user-granted MediaProjection consent. The app can process that PCM, but the source continues playing normally: capture is a tap/copy, not an insert effect. Playing the processed copy at the same time may create doubling, echo, or comb filtering. A source app can also disallow capture, and Android does not provide an ordinary app with authority to override that choice. This is the central product blocker, not a lack of DSP.

The distinction matters:

- **App-owned playback:** the app controls decoding and rendering. This remains the dependable standard-APK path and supports genuine multichannel-to-binaural rendering where the source/decoder provides those channels.
- **Android platform spatializer:** Android APIs query OEM/device spatialization capability and state; they do not let an app add a missing OEM effect.
- **Other apps' playback:** an experimental consent-based capture path is implemented in this repo. It is best-effort only and cannot promise YouTube Music, Spotify, DRM-protected streams, or every route. For apps that disallow capture, received audio will be absent/silent.
- **True system-wide replacement:** requires OEM/system-level audio effect integration, or device-specific privileged/root mechanisms. A normal APK cannot guarantee it. An app developer SDK/integration is another possible route if a streaming app chooses to cooperate.

## What the product can and cannot promise

### Can promise

- A standalone audio player with a user-controlled spatial rendering mode.
- Binaural rendering from supported multichannel sources, with stereo headphone output.
- A bypass switch, level matching, safe output gain, and transparent indication of what processing is active.
- Operation on devices without a Dolby-branded feature, subject to supported Android audio output and device testing.

### Cannot promise

- Dolby Atmos decoding, licensing, branding, compatibility, or identical sound quality. Dolby Atmos is a content/production and rendering ecosystem that includes channel beds, audio objects and spatial metadata; an ordinary stereo track does not contain those object positions to recover.
- Automatic processing of YouTube, Spotify, games, calls, or every other app from a normal APK.
- The same spatial result for all ears/headphones. HRTFs are listener-dependent, and a generic profile is an approximation.
- Head tracking from the phone alone as a substitute for a compatible headset tracker. Phone motion is not the same as head pose while wearing headphones.
- Spatial audio from stereo as if it were a genuine discrete 3D mix. Stereo virtualization can widen/reposition cues, but cannot reliably reconstruct the original scene.

Avoid the Dolby Atmos name/logo in the product name, UI, marketing, or claims unless separately licensed. Use wording such as “binaural spatializer” or “headphone spatial audio.”

## Common technology, in practical terms

1. **Channel-based surround** (for example 5.1 or 7.1) has fixed speaker feeds. A binaural renderer treats those channels as virtual speakers and filters them for left/right headphone presentation.
2. **Object-based audio** carries audio elements plus positional metadata so a renderer can place and move those elements for the target playback system. Dolby Atmos is one proprietary ecosystem in this category; support for multichannel PCM alone is not Atmos decoding.
3. **Binaural rendering / HRTF filtering** models direction-dependent arrival time and spectral changes at the two ears. It is the core headphone technique for creating externalized front/side/rear/elevation cues. Head-related transfer functions differ between listeners; generic HRTFs often produce an inside-the-head or imprecise image for some users.
4. **Ambisonics** represents a sound field rather than fixed speaker channels and is useful for VR/360 content. It is a separate input format/renderer path, not a magic conversion for ordinary stereo songs.
5. **Head tracking** updates virtual source orientation as the listener turns their head. It needs suitable pose data and a low-latency, stable audio path. Keep it out of MVP until a compatible sensor route and latency are verified.

A realistic MVP should focus on reliable multichannel-to-binaural rendering and a tasteful, optional stereo mode, rather than attempting to decode proprietary Atmos bitstreams or infer object metadata from stereo.

## Proposed APK experience

### Capture-prototype flow

1. User starts capture inside the app and grants the Android `RECORD_AUDIO` permission and MediaProjection consent.
2. The app starts a foreground service and requests eligible `USAGE_MEDIA` / `USAGE_GAME` playback using Android's playback-capture API.
3. User switches to a streaming app. The app processes only audio frames Android makes available; there is no promise that a given service/source will permit this.
4. The app performs stereo processing and writes a stereo monitor signal to the current output route. This is a copy: the original source remains audible too, so this prototype is for capture/DSP investigation and may sound doubled. It does not insert/replace itself in the source app's audio path.
5. A persistent notification and an in-app control allow the user to stop capture. Captured samples are not persisted or sent over a network.

### Initial scope

- Native Android application, minimum API 29 (Android 10) for AudioPlaybackCapture.
- Consent-first foreground capture service; no hidden/background capture, cloud upload, account, or recording-to-file feature.
- First DSP stage is only a mild mid/side stereo-width effect for pipeline validation; it is not a multichannel Atmos decoder, HRTF renderer, or production-quality spatial processor.
- Headphones are the target route, but the prototype must disclose the duplicate-source limitation. A proper user experience needs system/OEM or cooperating source-app integration to replace the original signal.
- A separate app-owned local-file player is the viable fallback for a usable APK if capture restrictions prevent streaming-app support.

## Suggested technical architecture

```text
Playback-capture consent (MediaProjection)
      ↓
Android playback mix tap (eligible source apps only; copy, not source replacement)
      ↓ stereo PCM
Prototype stereo DSP stage (currently mid/side width only)
      ↓
AudioTrack monitor output (wired / USB / Bluetooth)
```

For the separate, dependable app-owned player path, use a user-selected file → Media3/decoder → channel mapper → virtual-speaker/HRTF binaural renderer → stereo output. The capture tap generally supplies an already mixed stereo signal, so object positions or original multichannel channels cannot be reconstructed from it.

- **Current prototype:** native Android Java activity/service with platform APIs only (no external runtime dependencies). A future app-owned player may use Kotlin and Media3/ExoPlayer for playback, file handling, transport controls, and supported decoder formats.
- **DSP:** isolate the spatializer behind a small renderer interface so it can be bypassed and benchmarked independently. Start with known multichannel layouts and a documented, licensed HRTF dataset or a clearly attributed renderer/library. Confirm redistribution and commercial-use terms before bundling any third-party code or HRTFs.
- **Performance:** if DSP profiling shows Kotlin/JVM processing is insufficient, implement the real-time processing core in C/C++ and use Oboe/AAudio for a low-latency native output path. Keep allocation, file I/O, locks, and expensive setup out of the real-time callback. Media3 output integration and a custom native pipeline are alternative designs; don't build both until measurements justify it.
- **Platform capability:** query Android's `AudioManager.spatializer` on supported API levels to report whether the system offers spatialization for the current route. Do not rely on it for the app's own DSP; do not mark already-rendered audio as ordinary spatializable multichannel content or risk double processing.
- **Routing:** test actual wired/USB/Bluetooth behavior. Bluetooth adds codec and buffering latency; the app must not claim head tracking unless a compatible tracker is detected and the pipeline latency is measured.
- **Distribution:** build a signed release APK from Android Gradle tooling. Keep signing keys out of source control. APK distribution is technically viable; Google Play distribution is also possible subject to current policy and target API requirements.

### DSP progression

1. Establish transparent PCM pass-through, channel mapping, clipping protection, and playback correctness.
2. Add multichannel virtual-speaker-to-binaural rendering with selectable generic HRTF profiles, modest room cues, and a latency/CPU budget.
3. Add optional stereo virtualization using restrained crossfeed/early reflections or other evaluated techniques, with a one-tap bypass and conservative defaults. Avoid claiming stereo has become object-based surround.
4. Evaluate personalization (HRTF selection or calibration) and head tracking only after the core quality is validated.

## Validation and acceptance criteria

Before calling the experience competitive, test it rather than relying on feature labels:

- Test the exact Nothing Phone model, Android version, firmware, and headphone routes (wired/USB/Bluetooth). The model and Android build were not specified, so device-specific support cannot yet be confirmed.
- Compare bypassed and processed audio at matched perceived loudness; check mono compatibility, channel mapping, clipping, dropouts, and codec/route changes.
- Use known multichannel test material with verified channel identification and licensed music/film samples for the separate app-owned renderer. For capture testing, use only services/devices where Android permits capture; do not try to bypass DRM or capture restrictions.
- Run a small, consent-based listening test across different listeners and headphones. Measure preference and localization accuracy separately; “wider” is not automatically “more accurate.”
- Measure underruns, CPU/battery cost, and end-to-end latency on representative devices. Keep a safe output ceiling and avoid aggressive boosts.
- Confirm pause/resume, audio focus, interruptions, Bluetooth disconnect/reconnect, and Android lifecycle behavior.
- For every source/route, make the active processing state visible and give users an immediate bypass.

A successful MVP means stable playback and a meaningful, preferred improvement for a target group on specified headphone routes—not parity with Dolby Atmos across arbitrary content and hardware.

## Risks and mitigations

| Risk | Mitigation |
|---|---|
| User expects all apps to be processed | Explain that capture is best-effort and source-policy dependent; do not claim system-wide replacement. Escalate replacement requirement to OEM/system or cooperating-app integration. |
| Generic HRTF does not externalize for some listeners | Offer a few licensed profiles, allow bypass, and treat personalization as a research phase. |
| Stereo processing sounds phasey or unnatural | Make it opt-in, level-match A/B, preserve mono compatibility, and default to conservative settings. |
| Phone/Bluetooth route has high latency or glitches | Benchmark route-specific behavior, use platform/native low-latency guidance where appropriate, and disclose head tracking limitations. |
| Decoder/renderer licensing or codec restrictions | Audit each dependency, codec, and dataset license before shipping; prefer open formats for the first prototype. |
| Marketing creates trademark or quality claims | Use descriptive generic terminology and avoid Dolby equivalence claims. |

## Phased roadmap

1. **Capture feasibility (implemented as an initial source prototype):** Android consent flow, foreground service, AudioPlaybackCapture, stereo processing stub, stop control, and visible limitations. Build and test on Android 10+; verify whether the intended sources emit capturable audio.
2. **Product decision gate:** decide whether best-effort capture with source audio still audible is useful at all. If the requirement is replacement/insert processing without audible doubling, stop standard-APK capture work and pursue OEM/system or cooperating streaming-app integration.
3. **Independent DSP quality track:** build a proper app-owned player for multichannel content and HRTF binaural rendering, with licensed content/HRTF data, measured performance, and Nothing Phone testing.
4. **Quality and release:** listening tests, route-specific tuning, battery/performance work, accessibility, privacy disclosures, dependency/license review, and signed APK packaging. Head tracking remains separate until sensor support and latency are measured.

## Research references

Official Android documentation:

- [Android spatial audio APIs](https://developer.android.com/media/grow/spatial-audio) — device/route capability checks, supported multichannel behavior, and app integration.
- [AOSP spatial audio architecture](https://source.android.com/docs/core/audio/spatial) — OEM/framework spatializer architecture; explains why the device implementation is not something a normal APK installs.
- [Capture video and audio playback](https://developer.android.com/media/platform/av-capture) — MediaProjection consent and AudioPlaybackCapture constraints.
- [Oboe low-latency audio guidance](https://developer.android.com/games/sdk/oboe/low-latency-audio) — native real-time output performance guidance.

Dolby technical background:

- [Dolby Atmos documentation for gaming](https://professional.dolby.com/gaming/gaming-getting-started/dolby-atmos-documentation/) — beds, audio objects, position metadata, and binaural headphone rendering. Dolby's descriptions are useful technical context, not evidence that this project can decode or reproduce Dolby Atmos.
