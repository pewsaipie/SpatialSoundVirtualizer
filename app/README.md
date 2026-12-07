# Android capture prototype

A minimal native Java app (minSdk 29 / Android 10) that demonstrates the supported Android playback-capture path and a simple real-time stereo-width stage.

## Build with GitHub Actions (cloud)

The workflow at `.github/workflows/android-build.yml` runs on pushes to `main` or `arena/**`, pull requests into `main`, and manual dispatch. It installs JDK 17, Gradle 8.9, and Android SDK 35, then runs `assembleDebug` and uploads the APK as the `spatial-sound-debug-apk` artifact for 14 days.

To download it after a successful run, open the repository's **Actions** tab, choose the **Android APK** run, and download the artifact from the run summary. On a pull request, open its **Checks** or **Actions** run and follow the same artifact link. The APK is `app-debug.apk` inside the downloaded artifact.

## Local build

Open the repository root in Android Studio with Android SDK 35 installed, or from the root run:

```sh
gradle assembleDebug
```

The debug APK is normally written to `app/build/outputs/apk/debug/app-debug.apk`. This workspace does not have Java, Gradle, or an Android SDK available, so the build must run in GitHub Actions or a configured local Android environment.

## Test on device

1. Install the debug APK on an Android 10+ device.
2. Start the app and press **Start audio capture**.
3. Grant the Android microphone permission (required by the platform API; the app uses playback capture, not microphone input).
4. Approve Android's MediaProjection capture prompt.
5. Switch to a media app and start playback. Return to Spatial Sound to change width or stop capture. The persistent notification also has a stop action.
6. Try the width slider at 0 for a pass-through comparison.

## Important limitations

- The source app must use a capturable audio usage and permit capture. Android can return silence for apps/content that block it; the app cannot override the policy. YouTube Music/Spotify support is not guaranteed and must be tested on-device.
- AudioPlaybackCapture copies audio; it does not mute, pause, or replace the original app's output. This prototype plays a processed copy concurrently, which can sound doubled or comb-filtered. Do not treat this as a finished streaming-app effect.
- The current effect is a modest mid/side width adjustment. It does not decode Atmos, restore object metadata, create a verified HRTF binaural render, or meet any Dolby-quality claim.
- Samples remain in memory and are not written to storage or transmitted. Capture ends if the user revokes the Android projection session or taps Stop.
- Seamless processing of other apps needs cooperation at system/OEM level or integration inside the source app; a normal APK cannot provide guaranteed replacement processing.
