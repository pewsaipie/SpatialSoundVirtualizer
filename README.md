# Spatial Sound Virtualizer

A small Android app for applying simple **Movie, Music, Voice, and Bass** presets to device playback. This iteration removes playback capture and re-output: it does not ask for microphone or screen-sharing consent, and it does not create a second copy of the audio.

## How this build applies effects

The app attempts Android's legacy **global output-mix AudioEffect** path (audio session `0`) using the platform Equalizer, BassBoost, and Virtualizer APIs. On phones that still expose/control that path, DSP is applied to the original system mix, so it can affect playback from other apps without loopback duplication. Android now deprecates global-mix insert effects, and OEM firmware may refuse or not implement them; the app reports failure rather than silently replaying captured audio. Actual support must be tested on the target Nothing Phone.

The presets are modest EQ curves and optional platform bass/virtualization effects. They are not a Dolby Atmos decoder, and do not guarantee Atmos-equivalent processing or spatial metadata.

## Build

The **Android APK** GitHub Actions workflow builds a debug APK on pushes to `main`/`arena/**`, pull requests into `main`, or manual dispatch; successful runs upload `spatial-sound-debug-apk` for 14 days. See [app build and test notes](app/README.md) and [product/technical design](docs/PRODUCT_DESIGN.md).
