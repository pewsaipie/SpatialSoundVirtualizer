#pragma once

// Conditioning for *derived* ambience/height channels.
//
// Stereo (and the derived parts of 5.1/7.1) synthesis creates rear and
// height signals as instantaneous scaled copies of the front channels.
// Summing many delayed-but-coherent copies through different HRTFs
// comb-filters: the result sounds phasey, grainy and front-anchored
// rather than enveloping. This stage breaks the coherence the way
// real ambience extraction does:
//
//   - each derived channel gets its own two-stage Schroeder allpass
//     diffuser (flat magnitude, frequency-dependent phase), decorrelating
//     it from its siblings and from the fronts;
//   - height channels additionally pass a gentle 650 Hz high-pass
//     (elevation cues live in the upper band; full-range mid copies in
//     the heights sound boxy and pull the image down);
//   - derived rear channels pass a diffuse 6 kHz low-pass (rears carry
//     ambience, not direct HF transients).
//
// Discrete bed channels (including 7.1 rears) are never touched.
// Allpass stages are magnitude-flat, so tonal balance and loudness are
// preserved; only inter-channel coherence changes.
//
// Threading: prepare() allocates on the control thread (called from
// loadFile before the stream starts); process()/reset() run on the
// audio thread with bounded loops and no allocation.

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "SpeakerLayout.h"

namespace spatial {

class SurroundConditioner {
 public:
  bool prepare(int sampleRate) {
    if (sampleRate <= 0) return false;
    sampleRate_ = sampleRate;
    const double scale = static_cast<double>(sampleRate) / 48000.0;
    for (int ch = 0; ch < kSpeakerCount; ++ch) {
      const ApParams p = paramsFor(ch);
      if (p.d1 <= 0) {
        buf1_[ch].clear();
        buf2_[ch].clear();
        continue;
      }
      const int d1 = std::max(7, static_cast<int>(std::lround(p.d1 * scale)));
      const int d2 = std::max(7, static_cast<int>(std::lround(p.d2 * scale)));
      len1_[ch] = d1;
      len2_[ch] = d2;
      buf1_[ch].assign(static_cast<std::size_t>(d1), 0.0f);
      buf2_[ch].assign(static_cast<std::size_t>(d2), 0.0f);
    }
    // One-pole HP (heights, 650 Hz) and LP (derived rears, 6 kHz).
    const double dt = 1.0 / sampleRate;
    const double rcHp = 1.0 / (2.0 * 3.14159265358979323846 * 650.0);
    hpAlpha_ = static_cast<float>(rcHp / (rcHp + dt));
    const double rcLp = 1.0 / (2.0 * 3.14159265358979323846 * 6000.0);
    lpAlpha_ = static_cast<float>(dt / (rcLp + dt));
    prepared_ = true;
    reset();
    return true;
  }

  bool prepared() const { return prepared_; }

  void reset() noexcept {
    for (int ch = 0; ch < kSpeakerCount; ++ch) {
      std::fill(buf1_[ch].begin(), buf1_[ch].end(), 0.0f);
      std::fill(buf2_[ch].begin(), buf2_[ch].end(), 0.0f);
      idx1_[ch] = 0;
      idx2_[ch] = 0;
      hpY_[ch] = 0.0f;
      hpX_[ch] = 0.0f;
      lpY_[ch] = 0.0f;
    }
  }

  // In-place conditioning of the derived channels for `layout`.
  // speakerBuffers[ch] must point to `frames` writable samples.
  void process(float* const* speakerBuffers, InputLayout layout,
               int frames) noexcept {
    if (!prepared_ || speakerBuffers == nullptr || frames <= 0) return;
    switch (layout) {
      case InputLayout::Surround71:
        conditionHeights(speakerBuffers, frames);
        break;
      case InputLayout::Surround51:
        conditionRear(kSpeakerRL, speakerBuffers, frames);
        conditionRear(kSpeakerRR, speakerBuffers, frames);
        conditionHeights(speakerBuffers, frames);
        break;
      case InputLayout::Stereo:
      case InputLayout::Mono:
      case InputLayout::DownmixStereo:
        conditionChannel(kSpeakerSL, speakerBuffers, frames, false, false);
        conditionChannel(kSpeakerSR, speakerBuffers, frames, false, false);
        conditionRear(kSpeakerRL, speakerBuffers, frames);
        conditionRear(kSpeakerRR, speakerBuffers, frames);
        conditionHeights(speakerBuffers, frames);
        break;
    }
  }

 private:
  struct ApParams {
    int d1;
    int d2;
    float g1;
    float g2;
  };

  // Per-channel Schroeder allpass delays (samples @ 48 kHz). Distinct
  // coprime-ish delays per channel decorrelate the derived copies.
  static ApParams paramsFor(int speaker) {
    switch (speaker) {
      case kSpeakerSL: return {211, 167, 0.60f, 0.50f};
      case kSpeakerSR: return {307, 229, 0.60f, 0.50f};
      case kSpeakerRL: return {149, 113, 0.60f, 0.50f};
      case kSpeakerRR: return {263, 191, 0.60f, 0.50f};
      case kSpeakerTFL: return {173, 127, 0.60f, 0.50f};
      case kSpeakerTFR: return {239, 181, 0.60f, 0.50f};
      case kSpeakerTRL: return {127, 97, 0.60f, 0.50f};
      case kSpeakerTRR: return {337, 251, 0.60f, 0.50f};
      default: return {0, 0, 0.0f, 0.0f};
    }
  }

  // One Schroeder allpass stage with a single delay line holding
  // b[n] = x[n] + g*y[n]; y[n] = -g*x[n] + b[n-D]. Magnitude-flat.
  static float allpassStage(float x, float* buf, int len, int& idx,
                            float g) noexcept {
    const float bd = buf[idx];
    const float y = -g * x + bd;
    buf[idx] = x + g * y;
    if (++idx >= len) idx = 0;
    return y;
  }

  void conditionChannel(int ch, float* const* speakerBuffers, int frames,
                        bool highPass, bool lowPass) noexcept {
    float* buf = speakerBuffers[ch];
    if (buf == nullptr || buf1_[ch].empty()) return;
    const ApParams p = paramsFor(ch);
    float* b1 = buf1_[ch].data();
    float* b2 = buf2_[ch].data();
    int i1 = idx1_[ch];
    int i2 = idx2_[ch];
    float hpY = hpY_[ch];
    float hpX = hpX_[ch];
    float lpY = lpY_[ch];
    for (int i = 0; i < frames; ++i) {
      float x = buf[i];
      if (highPass) {
        x = hpAlpha_ * (hpY + x - hpX);
        hpX = buf[i];
        hpY = x;
      }
      x = allpassStage(x, b1, len1_[ch], i1, p.g1);
      x = allpassStage(x, b2, len2_[ch], i2, p.g2);
      if (lowPass) {
        lpY += lpAlpha_ * (x - lpY);
        x = lpY;
      }
      buf[i] = x;
    }
    idx1_[ch] = i1;
    idx2_[ch] = i2;
    hpY_[ch] = hpY;
    hpX_[ch] = hpX;
    lpY_[ch] = lpY;
  }

  void conditionHeights(float* const* speakerBuffers, int frames) noexcept {
    conditionChannel(kSpeakerTFL, speakerBuffers, frames, true, false);
    conditionChannel(kSpeakerTFR, speakerBuffers, frames, true, false);
    conditionChannel(kSpeakerTRL, speakerBuffers, frames, true, false);
    conditionChannel(kSpeakerTRR, speakerBuffers, frames, true, false);
  }

  void conditionRear(int ch, float* const* speakerBuffers, int frames) noexcept {
    conditionChannel(ch, speakerBuffers, frames, false, true);
  }

  std::array<std::vector<float>, kSpeakerCount> buf1_;
  std::array<std::vector<float>, kSpeakerCount> buf2_;
  std::array<int, kSpeakerCount> len1_{};
  std::array<int, kSpeakerCount> len2_{};
  std::array<int, kSpeakerCount> idx1_{};
  std::array<int, kSpeakerCount> idx2_{};
  std::array<float, kSpeakerCount> hpY_{};
  std::array<float, kSpeakerCount> hpX_{};
  std::array<float, kSpeakerCount> lpY_{};
  float hpAlpha_ = 1.0f;
  float lpAlpha_ = 0.0f;
  int sampleRate_ = 0;
  bool prepared_ = false;
};

}  // namespace spatial
