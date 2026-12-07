# Spatial Sound Virtualizer

An Android-first project exploring **app-level headphone spatialization**: rendering supported multichannel audio, and optionally stereo audio, into a convincing binaural stereo mix. The goal is to make spatial listening available on more phones and headphones—not to claim Dolby Atmos compatibility or replace an OEM/system audio effect.

## Product direction

The application now has an **early Android playback-capture prototype**. It asks for Android's MediaProjection consent, requests permitted media/game playback through `AudioPlaybackCapture`, applies a small mid/side stereo-width experiment, and outputs that processed copy. The user can adjust the effect and stop the foreground capture session.

Important platform boundary: Android capture is a copy, not an interception/replacement of the source app's signal. The original YouTube Music/Spotify audio continues playing, so outputting the processed copy concurrently can produce a doubled/comb-filtered sound. Android also requires explicit user consent and lets source apps block capture. Therefore this prototype tests the permitted capture path; it does **not** meet the requested seamless system-wide replacement behavior. A normal third-party APK cannot override those rules or install an OEM-level audio effect.

The project can continue with the maximum compliant capture experiment and develop the DSP independently. A truly system-wide on-par effect requires OEM/platform integration (or device-specific privileged/root mechanisms); processing app-owned playback remains the dependable standard-APK route. Spatial quality also needs listening/performance validation—“on par with Dolby” is a target to measure, not something an early stereo-width effect can claim.

See [Product and technical design](docs/PRODUCT_DESIGN.md) for technical boundaries and roadmap. See [Android capture prototype](app/README.md) for build and test instructions.

## Current status

The native Android project is scaffolded under `app/`. The **Android APK** GitHub Actions workflow builds a debug APK on pushes to `main`/`arena/**`, pull requests into `main`, or manual dispatch; successful runs upload `spatial-sound-debug-apk` for 14 days. See [Android capture prototype](app/README.md) for local build and artifact instructions. This workspace has no Java/Android SDK installed, so the APK has not yet been built or device-tested here.
