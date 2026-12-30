#pragma once

// Generated room ambience (synthetic hall reflections).
//
// Rerouted side signal can only envelop where the source mix is
// already wide; a narrow/direct mix has nothing to route. Real
// binaural renderers (e.g. Atmos for headphones) therefore also
// render a room around the listener. This stage synthesises that
// room from the program itself: each front (25% crossfeed) excites
// a Freeverb-style network (8 damped feedback combs + series
// allpasses, Schroeder/Freeverb topology), band-limited to
// 250 Hz-5 kHz so it can never muddy bass or brighten the fronts,
// and taps feed only the side/rear/height speakers. The front bed
// is untouched, so tonal identity and loudness parity are
// preserved by construction; the ambience simply makes the space
// bigger, including during direct passages.
//
// The wet level follows the program naturally (combs are driven
// by the signal), and a mix factor (shared with the UI surround
// toggle via setMix) gates the whole layer: at 0 the output is
// the dry front bed exactly as before.
//
// Threading: prepare() allocates comb/allpass buffers on the
// control thread; process()/reset() are zero-allocation pure
// per-sample recurrences, safe for the audio thread. setMix() is
// a single atomic store.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <vector>

#include "SpeakerLayout.h"

namespace spatial {

class GeneratedRoomAmbience {
 public:
  bool prepare(int sampleRate) {
    if (sampleRate <= 0) return false;
    sampleRate_ = sampleRate;
    const double scale = static_cast<double>(sampleRate) / 44100.0;
    // Freeverb comb tunings (samples @ 44.1 kHz), mutually prime
    // so the summed tail is dense and unfocused.
    static const int kCombBase[kCombCount] = {1116, 1188, 1277, 1356,
                                              1422, 1491, 1557, 1617};
    for (int i = 0; i < kCombCount; ++i) {
      combLen_[i] = std::max(1, static_cast<int>(std::lround(kCombBase[i] * scale)));
      combBuf_[i].assign(static_cast<std::size_t>(combLen_[i]), 0.0f);
    }
    static const int kAllpassBase[kAllpassCount] = {556, 441, 341, 225};
    for (int i = 0; i < kAllpassCount; ++i) {
      apLen_[i] = std::max(1, static_cast<int>(std::lround(kAllpassBase[i] * scale)));
      apBuf_[i].assign(static_cast<std::size_t>(apLen_[i]), 0.0f);
    }
    hpCoeff_ = makeHighPass(250.0, sampleRate);
    lpCoeff_ = makeLowPass(5000.0, sampleRate);
    prepared_ = true;
    reset();
    return true;
  }

  bool prepared() const { return prepared_; }

  void setMix(float mix) noexcept {
    if (mix < 0.0f) mix = 0.0f;
    if (mix > 1.0f) mix = 1.0f;
    mix_.store(mix, std::memory_order_relaxed);
  }

  float mix() const noexcept { return mix_.load(std::memory_order_relaxed); }

  void reset() noexcept {
    for (auto& buf : combBuf_) std::fill(buf.begin(), buf.end(), 0.0f);
    for (auto& buf : apBuf_) std::fill(buf.begin(), buf.end(), 0.0f);
    combIdx_.fill(0);
    combLp_.fill(0.0f);
    apIdx_.fill(0);
    hpState_.fill(BiquadState{});
    lpState_.fill(BiquadState{});
  }

  // Adds ambience taps into the side/rear/height buffers of
  // `speakerOutputs`, excited separately by FL and FR.
  // All 12 pointers must be valid for `frames` samples.
  void process(float* const* speakerOutputs, int frames) noexcept {
    if (!prepared_ || speakerOutputs == nullptr || frames <= 0) return;
    float* const fl = speakerOutputs[kSpeakerFL];
    float* const fr = speakerOutputs[kSpeakerFR];
    float* const sl = speakerOutputs[kSpeakerSL];
    float* const sr = speakerOutputs[kSpeakerSR];
    float* const rl = speakerOutputs[kSpeakerRL];
    float* const rr = speakerOutputs[kSpeakerRR];
    float* const tfl = speakerOutputs[kSpeakerTFL];
    float* const tfr = speakerOutputs[kSpeakerTFR];
    float* const trl = speakerOutputs[kSpeakerTRL];
    float* const trr = speakerOutputs[kSpeakerTRR];
    if (!fl || !fr || !sl || !sr || !rl || !rr || !tfl || !tfr || !trl ||
        !trr)
      return;

    const float wet = mix_.load(std::memory_order_relaxed) * kMasterWet;
    std::array<BiquadState, 2> hpS = hpState_;
    std::array<BiquadState, 2> lpS = lpState_;
    for (int i = 0; i < frames; ++i) {
      // Stereo excitation (25% crossfeed): a centred source drives
      // both halves equally; a wide source decorrelates the room.
      float excL = fl[i] * 0.75f + fr[i] * 0.25f;
      float excR = fr[i] * 0.75f + fl[i] * 0.25f;
      excL = biquadStep(hpCoeff_, hpS[0], excL);
      excL = biquadStep(lpCoeff_, lpS[0], excL);
      excL *= kInputGain;
      excR = biquadStep(hpCoeff_, hpS[1], excR);
      excR = biquadStep(lpCoeff_, lpS[1], excR);
      excR *= kInputGain;

      float sumL = 0.0f, sumR = 0.0f;
      for (int c = 0; c < 4; ++c) sumL += combStep(c, excL);
      for (int c = 4; c < 8; ++c) sumR += combStep(c, excR);
      const float apL1 = allpassStep(0, sumL);
      const float apL2 = allpassStep(1, apL1);
      const float apR1 = allpassStep(2, sumR);
      const float apR2 = allpassStep(3, apR1);

      sl[i] += apL1 * (0.22f * wet);
      sr[i] += apR1 * (0.22f * wet);
      rl[i] += apL1 * (0.55f * wet);
      rr[i] += apR1 * (0.55f * wet);
      tfl[i] += apL2 * (0.44f * wet);
      tfr[i] += apR2 * (0.44f * wet);
      trl[i] += apL1 * (0.35f * wet);
      trr[i] += apR1 * (0.35f * wet);
    }
    hpState_ = hpS;
    lpState_ = lpS;
  }

 private:
  static constexpr int kCombCount = 8;
  static constexpr int kAllpassCount = 4;
  static constexpr float kFeedback = 0.58f;   // comb feedback (< 1: stable)
  static constexpr float kDampCoeff = 0.25f;  // in-loop LP tracking rate
  static constexpr float kInputGain = 0.24f;
  static constexpr float kMasterWet = 0.80f;

  struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
  };

  struct BiquadState {
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
  };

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

  // Damped feedback comb (Freeverb topology). Bounded-clamped
  // write as instability insurance; with feedback < 1 and the
  // lossy in-loop LP the loop is stable for bounded input.
  float combStep(int c, float in) noexcept {
    float* buf = combBuf_[c].data();
    const int idx = combIdx_[c];
    const float out = buf[idx];
    float lp = combLp_[c];
    lp += kDampCoeff * (out - lp);
    combLp_[c] = lp;
    float v = in + kFeedback * lp;
    if (v > 2.0f) v = 2.0f;
    if (v < -2.0f) v = -2.0f;
    buf[idx] = v;
    combIdx_[c] = (idx + 1 >= combLen_[c]) ? 0 : idx + 1;
    return out;
  }

  // Schroeder allpass (magnitude-flat), gain 0.5.
  float allpassStep(int a, float x) noexcept {
    float* buf = apBuf_[a].data();
    const int idx = apIdx_[a];
    const float bd = buf[idx];
    const float y = -0.5f * x + bd;
    buf[idx] = x + 0.5f * y;
    apIdx_[a] = (idx + 1 >= apLen_[a]) ? 0 : idx + 1;
    return y;
  }

  std::array<std::vector<float>, kCombCount> combBuf_{};
  std::array<std::vector<float>, kAllpassCount> apBuf_{};
  std::array<int, kCombCount> combLen_{};
  std::array<int, kCombCount> combIdx_{};
  std::array<float, kCombCount> combLp_{};
  std::array<int, kAllpassCount> apLen_{};
  std::array<int, kAllpassCount> apIdx_{};
  Biquad hpCoeff_{};
  Biquad lpCoeff_{};
  std::array<BiquadState, 2> hpState_{};
  std::array<BiquadState, 2> lpState_{};
  std::atomic<float> mix_{1.0f};
  int sampleRate_ = 0;
  bool prepared_ = false;
};

}  // namespace spatial
