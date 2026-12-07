# Android app

Native Java APK with four simple presets and a best-effort Android output-mix effects path.

## Build in GitHub Actions

`.github/workflows/android-build.yml` runs on pushes to `main` or `arena/**`, pull requests into `main`, and manual dispatch. It sets up JDK 17, Gradle 8.9, Android SDK 35, builds with `assembleDebug`, and uploads `spatial-sound-debug-apk` for 14 days.

Open the repository's **Actions** tab, select the successful **Android APK** run, and download the artifact from the run summary. The APK is `app-debug.apk` inside the downloaded artifact. The same run is linked in the PR's Checks tab.

## Presets

Choose Movie, Music, Voice, or Bass. Select **Sound effects off** or use **Turn off** in the foreground-service notification to release effects. The service attempts Android `AudioEffect` engines on output-mix session `0`; it does not capture or replay other apps' audio.

## Device-support caveat

Global output-mix insert effects are deprecated by Android and depend on the OEM audio-effects implementation. The app checks whether it can control the Equalizer and shows an error if it cannot. BassBoost and Virtualizer are optional. A successful CI build only verifies compilation/package creation; real support and sound quality must be tested on the target Nothing Phone and its wired/USB/Bluetooth routes.
