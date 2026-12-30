#pragma once

// Diffuseness-steered stereo upmix (the core of how real
// object upmixers — Dolby Surround, DTS Neural:X — work).
//
// The front channels ALWAYS carry the dry L/R untouched (quality
// guarantee); this stage only decides how much of the *ambience*
// reaches the derived surrounds/heights. The input is split into
// four bands (subtractive 2nd-order Butterworth lowpasses at
// 300 Hz / 1.2 kHz / 4 kHz). Per band, smoothed interchannel
// statistics estimate diffuseness:
//
//   rho     = E[L*R] / sqrt(E[L^2] * E[R^2])   (correlation)
//   balance = 1 - |E[L^2]-E[R^2]| / (E[L^2]+E[R^2])
//   diffuse = (1 - |rho|) * balance            in [0, 1]
//
// A centred/direct source has |rho| ~ 1 (diffuse ~ 0) and a hard
// pan has balance ~ 0 (diffuse ~ 0): both stay in the fronts.
// Decorrelated, level-balanced content (hall ambience, wide pads)
// has diffuse ~ 1 and is routed strongly to the surround/height
// layer. Per-band gains then shape where the ambience lands:
// presence bands (1.2-4 kHz) drive envelopment, bass stays front.
//
// Stereo layout only; 5.1/7.1 discrete beds and Mono/Downmix use
// the fixed upmix in SpeakerLayout.h. Downstream, the
// SurroundConditioner still band-shapes and decorrelates every
// derived channel, and gates them with the surround mix factor.
//
// Threading: prepare() computes coefficients on the control
// thread; process()/reset() are zero-allocation per-sample loops
// with fixed state, safe for the audio thread (called via the
// engine's 512-frame staging, like upmixBlock).

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>

#include "SpeakerLayout.h"

namespace spatial {

class SteeredUpmixer {
 public:
  bool prepare(int sampleRate) {
    if (sampleRate <= 0) return false;
    sampleRate_ = sampleRate;
    lpCoeff_[0] = makeLowPass(300.0, sampleRate);
    lpCoeff_[1] = makeLowPass(1200.0, sampleRate);
    lpCoeff_[2] = makeLowPass(4000.0, sampleRate);
    // ~80 ms energy smoothing: slow enough to not pump on
    // transients, fast enough to follow musical changes.
    smoothCoeff_ =
        static_cast<float>(std::exp(-1.0 / (0.080 * sampleRate)));
    prepared_ = true;
    reset();
    return true;
  }

  bool prepared() const { return prepared_; }

  // Codec-aware dose (control thread): scales the diffuseness steer
  // for lossy sources so ambience synthesis does not smear codec
  // artifacts (pre-echo, joint-stereo HF) across channels. 1.0 =
  // full dose (FLAC); see LossyProfile.h. Survives reset().
  void setLossyFactor(float factor) noexcept {
    if (factor < 0.4f) factor = 0.4f;
    if (factor > 1.0f) factor = 1.0f;
    lossyFactor_.store(factor, std::memory_order_relaxed);
  }
  float lossyFactor() const noexcept {
    return lossyFactor_.load(std::memory_order_relaxed);
  }

  void reset() noexcept {
    for (auto& ear : lpState_) {
      for (auto& st : ear) st = BiquadState{};
    }
    // Initialise trackers as perfectly correlated so the steer
    // starts at its minimum (fronts) and opens up as real
    // diffuseness is measured.
    eL_.fill(1e-6f);
    eR_.fill(1e-6f);
    eLR_.fill(1e-6f);
  }

  // Stereo-only process: `frames` interleaved stereo samples into
  // the 12 planar speaker buffers (same contract as upmixBlock).
  void process(const float* interleaved, int frames,
               float* const* speakerOutputs) noexcept {
    if (!prepared_ || interleaved == nullptr ||
        speakerOutputs == nullptr || frames <= 0) {
      return;
    }
    float* const fl = speakerOutputs[kSpeakerFL];
    float* const fr = speakerOutputs[kSpeakerFR];
    float* const c = speakerOutputs[kSpeakerC];
    float* const lfe = speakerOutputs[kSpeakerLFE];
    float* const sl = speakerOutputs[kSpeakerSL];
    float* const sr = speakerOutputs[kSpeakerSR];
    float* const rl = speakerOutputs[kSpeakerRL];
    float* const rr = speakerOutputs[kSpeakerRR];
    float* const tfl = speakerOutputs[kSpeakerTFL];
    float* const tfr = speakerOutputs[kSpeakerTFR];
    float* const trl = speakerOutputs[kSpeakerTRL];
    float* const trr = speakerOutputs[kSpeakerTRR];
    if (!fl || !fr || !c || !lfe || !sl || !sr || !rl || !rr || !tfl ||
        !tfr || !trl || !trr) {
      return;
    }

    const float a = smoothCoeff_;
    const float b = 1.0f - a;
    for (int i = 0; i < frames; ++i) {
      const float l = interleaved[i * 2];
      const float r = interleaved[i * 2 + 1];

      const float lpL0 = biquadStep(lpCoeff_[0], lpState_[0][0], l);
      const float lpL1 = biquadStep(lpCoeff_[1], lpState_[0][1], l);
      const float lpL2 = biquadStep(lpCoeff_[2], lpState_[0][2], l);
      const float lpR0 = biquadStep(lpCoeff_[0], lpState_[1][0], r);
      const float lpR1 = biquadStep(lpCoeff_[1], lpState_[1][1], r);
      const float lpR2 = biquadStep(lpCoeff_[2], lpState_[1][2], r);
      const float bandL[4] = {lpL0, lpL1 - lpL0, lpL2 - lpL1, l - lpL2};
      const float bandR[4] = {lpR0, lpR1 - lpR0, lpR2 - lpR1, r - lpR2};

      float vSL = 0.0f, vSR = 0.0f, vRL = 0.0f, vRR = 0.0f;
      float vTFL = 0.0f, vTFR = 0.0f, vTRL = 0.0f, vTRR = 0.0f;
      for (int band = 0; band < 4; ++band) {
        const float bl = bandL[band];
        const float br = bandR[band];
        const float midEnergy = a * eL_[band] + b * bl * bl;
        const float rightEnergy = a * eR_[band] + b * br * br;
        const float crossEnergy = a * eLR_[band] + b * bl * br;
        eL_[band] = midEnergy;
        eR_[band] = rightEnergy;
        eLR_[band] = crossEnergy;

        float rho = 0.0f;
        const float denom = std::sqrt(std::max(eL_[band] * eR_[band], 1e-12f));
        if (denom > 0.0f) rho = crossEnergy / denom;
        if (rho > 1.0f) rho = 1.0f;
        if (rho < -1.0f) rho = -1.0f;
        const float sumE = eL_[band] + eR_[band];
        const float balance =
            (sumE > 1e-12f) ? 1.0f - std::fabs(eL_[band] - eR_[band]) / sumE
                            : 0.0f;
        const float diffuse = (1.0f - std::fabs(rho)) * balance;
        float steer = (0.60f + 0.75f * diffuse) *
                      lossyFactor_.load(std::memory_order_relaxed);
        if (steer > 1.30f) steer = 1.30f;

        const float mid = (bl + br) * 0.5f;
        const float side = (bl - br) * 0.5f;
        const float sSide = kSideGain[band] * steer * side;
        const float sRear = kRearGain[band] * steer * side;
        vSL += sSide;
        vSR -= sSide;
        vRL += sRear;
        vRR -= sRear;
        const float topFmid = kTopFMidGain[band] * steer * mid;
        const float topFside = kTopFSideGain[band] * steer * side;
        vTFL += topFmid + topFside;
        vTFR += topFmid - topFside;
        const float topRmid = kTopRMidGain[band] * steer * mid;
        const float topRside = kTopRSideGain[band] * steer * side;
        vTRL += topRmid + topRside;
        vTRR += topRmid - topRside;
      }

      fl[i] = l;
      fr[i] = r;
      // Broadband centre anchor: fills the measured FL+FR
      // summation dip around 1.3 kHz (per-band fill was tried and
      // rejected — subtractive band-filter phase lag turns it
      // destructive above 2 kHz).
      c[i] = (l + r) * 0.5f * 0.70f;
      lfe[i] = 0.0f;
      sl[i] = vSL;
      sr[i] = vSR;
      rl[i] = vRL;
      rr[i] = vRR;
      tfl[i] = vTFL;
      tfr[i] = vTFR;
      trl[i] = vTRL;
      trr[i] = vTRR;
    }
  }

 private:
  struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
  };

  struct BiquadState {
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
  };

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

  // Per-band derived gains (bands: <300 Hz, 300-1200, 1200-4000,
  // >4 kHz), multiplied by the diffuseness steer (0.60 direct ..
  // 1.30 fully diffuse). These are final effective gains.
  static constexpr float kSideGain[4] = {0.15f, 0.90f, 1.30f, 1.05f};
  static constexpr float kRearGain[4] = {0.06f, 0.70f, 1.00f, 0.70f};
  static constexpr float kTopFMidGain[4] = {0.00f, 0.10f, 0.30f, 0.25f};
  static constexpr float kTopFSideGain[4] = {0.00f, 0.18f, 0.38f, 0.34f};
  static constexpr float kTopRMidGain[4] = {0.00f, 0.06f, 0.20f, 0.16f};
  static constexpr float kTopRSideGain[4] = {0.00f, 0.13f, 0.28f, 0.24f};


  std::array<Biquad, 3> lpCoeff_{};
  std::array<std::array<BiquadState, 3>, 2> lpState_{};
  std::array<float, 4> eL_{};
  std::array<float, 4> eR_{};
  std::array<float, 4> eLR_{};
  float smoothCoeff_ = 1.0f;
  int sampleRate_ = 0;
  bool prepared_ = false;
  std::atomic<float> lossyFactor_{1.0f};
};

}  // namespace spatial
