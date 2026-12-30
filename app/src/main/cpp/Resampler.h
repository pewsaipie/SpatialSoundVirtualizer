#pragma once

// Streaming polyphase resampler (windowed-sinc, Kaiser window).
//
// The engine opens the Oboe stream at the device-native rate and
// resamples the decoded FLAC frames to that rate on the decode thread.
// Without this, a file rate that differs from the hardware rate can
// play back at the wrong speed/pitch on direct (exclusive) output
// paths that bypass the system mixer resampler.
//
// Threading: prepare() runs on the control thread before the decode
// thread starts; process()/flush()/reset() are decode-thread only.
// reset() may be called by the decode thread when it executes a seek.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace spatial {

class Resampler {
 public:
  static constexpr int kHalfLen = 128;          // taps per side
  static constexpr int kTaps = 2 * kHalfLen;    // 256-tap kernel
  static constexpr int kPhases = 512;           // polyphase subdivisions
  static constexpr double kKaiserBeta = 10.5;

  bool prepare(int inputRate, int outputRate, int channels) {
    if (inputRate <= 0 || outputRate <= 0 || channels < 1) return false;
    inRate_ = inputRate;
    outRate_ = outputRate;
    channels_ = channels;
    step_ = static_cast<double>(inputRate) / outputRate;  // in per out
    // 0.97 guard band: puts the transition band below the output
    // Nyquist so aliasing rejection stays deep for content near it.
    scale_ = std::min(1.0, static_cast<double>(outputRate) / inputRate * 0.97);
    table_.assign(static_cast<std::size_t>(kPhases) * kTaps, 0.0f);
    buildTable();
    buffer_.clear();
    readPos_ = 0.0;
    flushed_ = false;
    ready_ = true;
    return true;
  }

  void reset() {
    buffer_.clear();
    readPos_ = 0.0;
    flushed_ = false;
  }

  bool ready() const { return ready_; }
  bool passthrough() const { return inRate_ == outRate_; }
  int inputRate() const { return inRate_; }
  int outputRate() const { return outRate_; }
  int channels() const { return channels_; }

  // Appends inFrames input frames and produces up to outCapacityFrames
  // output frames. Returns frames produced. Input is always fully
  // consumed (buffered internally if the output capacity is small).
  int process(const float* in, int inFrames, float* out, int outCapacityFrames) {
    if (!ready_ || in == nullptr || out == nullptr || inFrames < 0 ||
        outCapacityFrames <= 0) {
      return 0;
    }
    if (passthrough()) {
      const int n = std::min(inFrames, outCapacityFrames);
      std::memcpy(out, in, static_cast<std::size_t>(n) * channels_ * sizeof(float));
      return n;
    }
    appendInput(in, inFrames);
    const int produced = produce(out, outCapacityFrames, false);
    compact();
    return produced;
  }

  // Emits the remaining tail (zero-padded lookahead) after the last
  // process() call. Returns frames produced; subsequent calls return 0
  // until reset()/prepare().
  int flush(float* out, int outCapacityFrames) {
    if (!ready_ || out == nullptr || outCapacityFrames <= 0 || flushed_) return 0;
    if (passthrough()) {
      flushed_ = true;
      return 0;
    }
    const double endPos = static_cast<double>(bufferFrames());
    int produced = 0;
    while (produced < outCapacityFrames && readPos_ < endPos) {
      produceOne(out + static_cast<std::size_t>(produced) * channels_);
      ++produced;
    }
    flushed_ = true;
    compact();
    return produced;
  }

 private:
  std::size_t bufferFrames() const {
    return channels_ > 0 ? buffer_.size() / static_cast<std::size_t>(channels_) : 0;
  }

  static double i0(double x) {
    double total = 1.0;
    double term = 1.0;
    const double xx = (x * x) / 4.0;
    for (int k = 1; k < 40; ++k) {
      term *= xx / static_cast<double>(k * k);
      total += term;
      if (term < 1e-15) break;
    }
    return total;
  }

  void buildTable() {
    const double denom = i0(kKaiserBeta);
    const double pi = 3.14159265358979323846;
    for (int ph = 0; ph < kPhases; ++ph) {
      const double frac = static_cast<double>(ph) / kPhases;
      float sum = 0.0f;
      float* row = &table_[static_cast<std::size_t>(ph) * kTaps];
      for (int j = 0; j < kTaps; ++j) {
        const double d = (j - kHalfLen) - frac;  // inputPos - outputPos
        double v = 0.0;
        if (std::abs(d) < kHalfLen) {
          const double t = d * scale_;
          const double sinc = std::abs(t) < 1e-12
                                  ? 1.0
                                  : std::sin(pi * t) / (pi * t);
          const double r = d / kHalfLen;
          const double w = i0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - r * r))) / denom;
          v = sinc * w * scale_;
        }
        row[j] = static_cast<float>(v);
        sum += row[j];
      }
      if (sum != 0.0f) {  // unity DC gain per phase
        const float inv = 1.0f / sum;
        for (int j = 0; j < kTaps; ++j) row[j] *= inv;
      }
    }
  }

  void appendInput(const float* in, int inFrames) {
    if (inFrames <= 0) return;
    const std::size_t old = buffer_.size();
    buffer_.resize(old + static_cast<std::size_t>(inFrames) * channels_);
    std::memcpy(buffer_.data() + old, in,
                static_cast<std::size_t>(inFrames) * channels_ * sizeof(float));
  }

  void compact() {
    const long drop = static_cast<long>(std::floor(readPos_)) - kHalfLen;
    if (drop <= 0) return;
    const std::size_t dropFrames = static_cast<std::size_t>(
        std::min<long>(drop, static_cast<long>(bufferFrames())));
    if (dropFrames == 0) return;
    const std::size_t dropSamples = dropFrames * static_cast<std::size_t>(channels_);
    std::memmove(buffer_.data(), buffer_.data() + dropSamples,
                 (buffer_.size() - dropSamples) * sizeof(float));
    buffer_.resize(buffer_.size() - dropSamples);
    readPos_ -= static_cast<double>(dropFrames);
  }

  // Produces one output frame at readPos_ (zero-pads outside the buffer).
  void produceOne(float* outFrame) {
    const long base = static_cast<long>(std::floor(readPos_));
    const double frac = readPos_ - static_cast<double>(base);
    const double phasePos = frac * kPhases;
    int phase = static_cast<int>(phasePos);
    if (phase < 0) phase = 0;
    if (phase >= kPhases) phase = kPhases - 1;
    const float rem = static_cast<float>(phasePos - phase);
    const float* row0 = &table_[static_cast<std::size_t>(phase) * kTaps];
    const float* row1 =
        &table_[static_cast<std::size_t>((phase + 1) % kPhases) * kTaps];
    // Interpolate between polyphase rows: effective phase resolution
    // becomes kPhases^2. Without this, phase quantization alone caps
    // alias rejection near -57 dB regardless of kernel length.
    float taps[kTaps];
    const float w0 = 1.0f - rem;
    for (int j = 0; j < kTaps; ++j) taps[j] = row0[j] * w0 + row1[j] * rem;
    const long frames = static_cast<long>(bufferFrames());
    for (int ch = 0; ch < channels_; ++ch) {
      double acc = 0.0;
      for (int j = 0; j < kTaps; ++j) {
        const long idx = base - kHalfLen + j;
        if (idx < 0 || idx >= frames) continue;
        acc += taps[j] * buffer_[static_cast<std::size_t>(idx) * channels_ + ch];
      }
      outFrame[ch] = static_cast<float>(acc);
    }
    readPos_ += step_;
  }

  int produce(float* out, int outCapacityFrames, bool /*finalFlush*/) {
    int produced = 0;
    const long frames = static_cast<long>(bufferFrames());
    while (produced < outCapacityFrames) {
      const long base = static_cast<long>(std::floor(readPos_));
      // Require full lookahead so early samples are not truncated.
      if (base + kHalfLen - 1 >= frames) break;
      produceOne(out + static_cast<std::size_t>(produced) * channels_);
      ++produced;
    }
    return produced;
  }

  int inRate_ = 0;
  int outRate_ = 0;
  int channels_ = 0;
  double step_ = 1.0;
  double scale_ = 1.0;
  bool ready_ = false;
  bool flushed_ = false;
  double readPos_ = 0.0;
  std::vector<float> table_;
  std::vector<float> buffer_;
};

}  // namespace spatial
