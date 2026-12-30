# OpenAtmos

OpenAtmos is an open-source spatial-audio engine project. This repository retains the existing Android output-effects prototype while introducing a decoupled, portable C++17 DSP core and desktop WAV testbench. Phase 1 is a development foundation; it does not claim calibrated HRTF quality or full production-ready multi-channel rendering.

> **Android pivot (current):** the app is now a dedicated local FLAC player with a native C++ binaural engine — `dr_flac` decode from a Storage Access Framework file descriptor, adaptive stereo/5.1/7.1 upmixing into a virtual 7.1.4 layout, and 11-speaker overlap-add HRTF convolution (KissFFT) written to a low-latency Oboe stream. See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the audit, file tree, threading model, and Phase-1 limitations.

## Phase 1 layout

```text
AGENTS.md                         mandatory real-time DSP rules
CLAUDE.md                         agent instructions (points to AGENTS.md)
CMakeLists.txt                    CMake project and optional libmysofa FetchContent
dsp-core/include/openatmos        public C++17 real-time API
dsp-core/src                     FFT convolver, upmixer, room, limiter, renderer
desktop-cli                      WAV renderer and RTF benchmark
tests                            convolution and allocation-contract tests
scripts/download-hrtf.sh         downloads MIT KEMAR SOFA on demand
app                              Android FLAC player (Kotlin UI + C++/Oboe engine; see docs/ARCHITECTURE.md)
docs/PRODUCT_DESIGN.md           original Android app/product scope
```

### Test with GitHub Actions

The **OpenAtmos DSP Phase 1** workflow (`.github/workflows/openatmos-dsp.yml`) runs on relevant DSP/CLI/test changes pushed to `main` or `arena/**`, on pull requests targeting `main`, and on manual dispatch. In GitHub, open **Actions → OpenAtmos DSP Phase 1 → Run workflow** to start it manually. A successful run builds the offline configuration, runs CTest, generates a short stereo WAV, invokes the CLI, and verifies the output WAV format. The workflow deliberately disables libmysofa fetching, so this checks the build and processing pipeline but does not validate real SOFA HRTF loading or perceived spatial quality.

### Build and test locally

```sh
cmake -S . -B build -DOPENATMOS_FETCH_MYSOFA=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`OPENATMOS_FETCH_MYSOFA` defaults to ON and FetchContent builds libmysofa for SOFA loading; disable it for offline builds (the renderer then starts with identity FIRs). SOFA loading requires the host zlib development package. The dataset is intentionally not committed. Obtain it with `scripts/download-hrtf.sh`; dataset license and provenance are documented in that script.

```sh
./build/desktop-cli/openatmos-render input.wav output.wav [path/to/file.sofa]
```

WAV accepts PCM 16/24/32-bit or float32 and 2–8 channels (channels beyond stereo are downmixed using common center/surround coefficients before spatialization). Supported rates are 44.1, 48, and 96 kHz. The CLI prints RTF; `<0.05x` is a performance target, not guaranteed on every host. Validate with long recordings, SOFA data, CPU profiling, and listening tests before treating this as production-ready.

## Real-time contract

All callback constraints are mandatory; see [AGENTS.md](AGENTS.md). Prepare resources off the audio thread, process only caller-provided fixed-size blocks, and communicate controls through lock-free atomics. Current callback code performs no heap allocation, filesystem work, logging, or locking. Phase 1 uses a local radix-2 FFT overlap-save FIR path, a Mid/Side 7.1.4 distributor, a lightweight eight-line room tail, and a -0.5 dBFS sample-peak limiter. Detailed perceptual validation and the later Android JNI/Compose and ARM NEON phases are not included yet.
