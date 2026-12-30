#pragma once

// Look-ahead peak limiter for the final stereo bus.
//
// Sits after the fixed master trim in the Oboe callback. With the
// trim set for loudness parity against the dry file, mastered-music
// peaks still overshoot occasionally (coherent speaker summation);
// this limiter catches those rare overshoots only:
//
//   - 256-sample (5.3 ms @ 48 kHz) look-ahead delay line: the peak
//     detector always sees a peak before it reaches the output tap,
//     so the gain is fully reduced in time — no soft-clip mush.
//   - Stereo-linked gain (one gain for both ears) preserves the
//     image; attack smoothing ~1 ms, release ~120 ms, so gain moves
//     are inaudible on program material. Below the ceiling the
//     limiter is exactly unity gain (bit-transparent, delayed).
//   - Ceiling 0.95 leaves a little headroom for any downstream
//     fixed-point conversion in the device path.
//
// Threading: prepare() allocates on the control thread; process()
// and reset() are zero-allocation streaming operations safe for the
// audio callback. reset() flushes the delay line (the first 256
// output samples are silence) — call it on seek/stream restart.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace spatial {

class PeakLimiter {
 public:
  static constexpr float kCeiling = 0.95f;
  static constexpr int kDelaySamples = 256;

  bool prepare(int sampleRate) {
    if (sampleRate <= 0) return false;
    sampleRate_ = sampleRate;
    bufL_.assign(kCapacity, 0.0f);
    bufR_.assign(kCapacity, 0.0f);
    const double sr = static_cast<double>(sampleRate);
    envDecay_ = static_cast<float>(std::exp(-1.0 / (0.120 * sr)));
    gainRelease_ = envDecay_;  // ~120 ms release pole
    attackCoeff_ = static_cast<float>(std::exp(-1.0 / (0.001 * sr)));  // ~1 ms
    prepared_ = true;
    reset();
    return true;
  }

  bool prepared() const { return prepared_; }
  float gain() const { return gain_; }

  void reset() noexcept {
    std::fill(bufL_.begin(), bufL_.end(), 0.0f);
    std::fill(bufR_.begin(), bufR_.end(), 0.0f);
    writePos_ = 0;
    env_ = 0.0f;
    gain_ = 1.0f;
  }

  // In-place limiting of one stereo sample pair. No-op (unity,
  // undelayed) until prepare() has succeeded.
  void process(float& l, float& r) noexcept {
    if (!prepared_) return;
    bufL_[static_cast<std::size_t>(writePos_)] = l;
    bufR_[static_cast<std::size_t>(writePos_)] = r;
    const float peak = std::max(std::fabs(l), std::fabs(r));
    if (peak > env_) {
      env_ = peak;
    } else {
      env_ *= envDecay_;
    }
    const float target = (env_ > kCeiling) ? (kCeiling / env_) : 1.0f;
    if (target < gain_) {
      gain_ += (1.0f - attackCoeff_) * (target - gain_);
    } else {
      gain_ += (1.0f - gainRelease_) * (target - gain_);
    }
    int readPos = writePos_ - kDelaySamples;
    if (readPos < 0) readPos += kCapacity;
    l = bufL_[static_cast<std::size_t>(readPos)] * gain_;
    r = bufR_[static_cast<std::size_t>(readPos)] * gain_;
    if (++writePos_ >= kCapacity) writePos_ = 0;
  }

 private:
  static constexpr int kCapacity = 1024;  // > kDelaySamples
  std::vector<float> bufL_;
  std::vector<float> bufR_;
  int writePos_ = 0;
  float env_ = 0.0f;
  float gain_ = 1.0f;
  float envDecay_ = 1.0f;
  float gainRelease_ = 1.0f;
  float attackCoeff_ = 0.0f;
  int sampleRate_ = 0;
  bool prepared_ = false;
};

}  // namespace spatial
