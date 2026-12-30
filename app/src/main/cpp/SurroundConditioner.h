#pragma once

// Conditioning for *derived* ambience/height channels.
//
// Stereo (and the derived parts of 5.1/7.1) synthesis creates rear and
// height signals as scaled copies of the front channels. Summing many
// full-band, coherent copies through different HRTFs comb-filters and
// smears the front image — the original recording ends up sounding
// worse than the dry file. This stage applies the opposite philosophy
// (the same one real upmixers use): leave the front bed untouched and
// let the derived channels carry only shaped ambience around it.
//
//   - Band shaping per derived channel (2nd-order RBJ biquads):
//       sides  350 Hz HP / 9 kHz LP   (bass stays in the fronts)
//       rears  400 Hz HP / 5.5 kHz LP (diffuse ambience, no direct HF)
//       heights 900 Hz HP / 7+6 kHz LP (presence-band elevation cues
//                                        only; full-range mid copies in
//                                        the heights sound boxy)
//   - Short two-stage Schroeder allpass diffusers per channel
//     (1.4-3.5 ms delays, gains 0.6/0.5): enough phase decorrelation
//     (measured peak cross-correlation 0.28, was 1.0) that siblings
//     stop combing against each other, short enough that transients
//     are not smeared into hash. (The v4 delays of 4-7 ms washed
//     dense material audibly even at the same gains.)
//   - A mix factor (setMix): scales every derived surround/height
//     channel toward 0. The synthesised stereo centre is NOT gated
//     (v9): with measured HRIRs it carries the FL+FR summation fill,
//     so mix=0 keeps a tonally flat front+centre bed while all
//     surround layers drop out.
//     Filter states keep tracking the input while muted, so
//     re-enabling is click-free.
//
// Discrete bed channels (including 7.1 rears and centre) are never
// touched. Allpass stages are magnitude-flat; the biquads are the
// only tonal shaping and they act on derived ambience only.
//
// Threading: prepare() allocates on the control thread (called from
// loadFile before the stream starts); process()/reset() run on the
// audio thread with bounded loops and no allocation. setMix() is a
// single atomic store, safe from any thread.

#include <array>
#include <atomic>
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
      hpCoeff_[ch] = makeHighPass(p.hpHz, sampleRate);
      lpCoeff_[ch] = makeLowPass(p.lpHz, sampleRate);
    }
    prepared_ = true;
    reset();
    return true;
  }

  bool prepared() const { return prepared_; }

  // Derived-channel mix in [0, 1]; 1 = full surround, 0 = fronts only.
  void setMix(float mix) noexcept {
    if (mix < 0.0f) mix = 0.0f;
    if (mix > 1.0f) mix = 1.0f;
    mix_.store(mix, std::memory_order_relaxed);
  }

  float mix() const noexcept { return mix_.load(std::memory_order_relaxed); }

  void reset() noexcept {
    for (int ch = 0; ch < kSpeakerCount; ++ch) {
      std::fill(buf1_[ch].begin(), buf1_[ch].end(), 0.0f);
      std::fill(buf2_[ch].begin(), buf2_[ch].end(), 0.0f);
      idx1_[ch] = 0;
      idx2_[ch] = 0;
      hpState_[ch] = BiquadState{};
      lpState_[ch] = BiquadState{};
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
        conditionChannel(kSpeakerSL, speakerBuffers, frames);
        conditionChannel(kSpeakerSR, speakerBuffers, frames);
        conditionRear(kSpeakerRL, speakerBuffers, frames);
        conditionRear(kSpeakerRR, speakerBuffers, frames);
        conditionHeights(speakerBuffers, frames);
        // The synthesised centre is intentionally NOT mix-gated:
        // with measured HRIRs the FL+FR ear sum dips ~9 dB near
        // 1.3 kHz without the centre fill, so mix=0 (surround
        // layers off) would sound hollow rather than transparent.
        // The toggle still removes every derived surround/height
        // channel (and the room layer, gated separately).
        break;
    }
  }

 private:
  struct ApParams {
    int d1;
    int d2;
    float g1;
    float g2;
    double hpHz;
    double lpHz;
  };

  struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
  };

  struct BiquadState {
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
  };

  // Per-channel parameters @ 48 kHz: allpass delays (short — see the
  // header note), gains, and band-shaping cutoffs. Distinct coprime-ish
  // delays per channel decorrelate the derived copies from each other.
  static ApParams paramsFor(int speaker) {
    switch (speaker) {
      case kSpeakerSL:  return {131, 97, 0.60f, 0.50f, 350.0, 9000.0};
      case kSpeakerSR:  return {149, 113, 0.60f, 0.50f, 350.0, 9000.0};
      case kSpeakerRL:  return {251, 191, 0.60f, 0.50f, 400.0, 5500.0};
      case kSpeakerRR:  return {197, 149, 0.60f, 0.50f, 400.0, 5500.0};
      case kSpeakerTFL: return {97, 73, 0.60f, 0.50f, 900.0, 7000.0};
      case kSpeakerTFR: return {127, 89, 0.60f, 0.50f, 900.0, 7000.0};
      case kSpeakerTRL: return {89, 67, 0.60f, 0.50f, 900.0, 6000.0};
      case kSpeakerTRR: return {157, 103, 0.60f, 0.50f, 900.0, 6000.0};
      default:          return {0, 0, 0.0f, 0.0f, 0.0, 0.0};
    }
  }

  // RBJ biquads, Q = 0.7071 (2nd-order Butterworth), a0-normalised.
  static Biquad makeHighPass(double freqHz, int sampleRate) {
    const double w0 = 2.0 * 3.14159265358979323846 * freqHz / sampleRate;
    const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752440);
    const double cosw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    Biquad b;
    b.b0 = static_cast<float>(((1.0 + cosw) * 0.5) / a0);
    b.b1 = static_cast<float>(-(1.0 + cosw) / a0);
    b.b2 = b.b0;
    b.a1 = static_cast<float>((-2.0 * cosw) / a0);
    b.a2 = static_cast<float>((1.0 - alpha) / a0);
    return b;
  }

  static Biquad makeLowPass(double freqHz, int sampleRate) {
    const double w0 = 2.0 * 3.14159265358979323846 * freqHz / sampleRate;
    const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752440);
    const double cosw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    Biquad b;
    b.b0 = static_cast<float>(((1.0 - cosw) * 0.5) / a0);
    b.b1 = static_cast<float>((1.0 - cosw) / a0);
    b.b2 = b.b0;
    b.a1 = static_cast<float>((-2.0 * cosw) / a0);
    b.a2 = static_cast<float>((1.0 - alpha) / a0);
    return b;
  }

  static float biquadStep(const Biquad& c, BiquadState& s, float x) noexcept {
    const float y = c.b0 * x + c.b1 * s.x1 + c.b2 * s.x2 - c.a1 * s.y1 -
                    c.a2 * s.y2;
    s.x2 = s.x1;
    s.x1 = x;
    s.y2 = s.y1;
    s.y1 = y;
    return y;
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

  void conditionChannel(int ch, float* const* speakerBuffers,
                        int frames) noexcept {
    float* buf = speakerBuffers[ch];
    if (buf == nullptr || buf1_[ch].empty()) return;
    const ApParams p = paramsFor(ch);
    const Biquad& hp = hpCoeff_[ch];
    const Biquad& lp = lpCoeff_[ch];
    BiquadState hpS = hpState_[ch];
    BiquadState lpS = lpState_[ch];
    const float mix = mix_.load(std::memory_order_relaxed);
    float* b1 = buf1_[ch].data();
    float* b2 = buf2_[ch].data();
    int i1 = idx1_[ch];
    int i2 = idx2_[ch];
    for (int i = 0; i < frames; ++i) {
      float x = biquadStep(hp, hpS, buf[i]);
      x = allpassStage(x, b1, len1_[ch], i1, p.g1);
      x = allpassStage(x, b2, len2_[ch], i2, p.g2);
      x = biquadStep(lp, lpS, x);
      buf[i] = x * mix;
    }
    idx1_[ch] = i1;
    idx2_[ch] = i2;
    hpState_[ch] = hpS;
    lpState_[ch] = lpS;
  }

  void conditionHeights(float* const* speakerBuffers, int frames) noexcept {
    conditionChannel(kSpeakerTFL, speakerBuffers, frames);
    conditionChannel(kSpeakerTFR, speakerBuffers, frames);
    conditionChannel(kSpeakerTRL, speakerBuffers, frames);
    conditionChannel(kSpeakerTRR, speakerBuffers, frames);
  }

  void conditionRear(int ch, float* const* speakerBuffers, int frames) noexcept {
    conditionChannel(ch, speakerBuffers, frames);
  }

  std::array<std::vector<float>, kSpeakerCount> buf1_;
  std::array<std::vector<float>, kSpeakerCount> buf2_;
  std::array<int, kSpeakerCount> len1_{};
  std::array<int, kSpeakerCount> len2_{};
  std::array<int, kSpeakerCount> idx1_{};
  std::array<int, kSpeakerCount> idx2_{};
  std::array<Biquad, kSpeakerCount> hpCoeff_{};
  std::array<Biquad, kSpeakerCount> lpCoeff_{};
  std::array<BiquadState, kSpeakerCount> hpState_{};
  std::array<BiquadState, kSpeakerCount> lpState_{};
  std::atomic<float> mix_{1.0f};
  int sampleRate_ = 0;
  bool prepared_ = false;
};

}  // namespace spatial
