#pragma once

// Virtual 7.1.4 speaker layout, adaptive input detection and upmixing.
//
// Speaker indices intentionally match openatmos::Speaker in dsp-core
// (include/openatmos/types.hpp) so the desktop core and this Android
// engine share one layout definition. Stereo coefficients are ported
// 1:1 from dsp-core's StereoUpmixer (width = 1.0) to keep parity.

#include <cstddef>

namespace spatial {

enum Speaker : int {
  kSpeakerFL = 0,
  kSpeakerFR,
  kSpeakerC,
  kSpeakerLFE,
  kSpeakerSL,
  kSpeakerSR,
  kSpeakerRL,
  kSpeakerRR,
  kSpeakerTFL,  // top front left  (azimuth -30 deg, elevation +45 deg)
  kSpeakerTFR,  // top front right (azimuth +30 deg, elevation +45 deg)
  kSpeakerTRL,  // top rear left   (azimuth -150 deg, elevation +45 deg)
  kSpeakerTRR,  // top rear right  (azimuth +150 deg, elevation +45 deg)
  kSpeakerCount
};

enum class InputLayout { Mono, Stereo, Surround51, Surround71, DownmixStereo };

// FLAC channel order follows the usual SMPTE assignment:
//   6ch: FL FR C LFE SL SR
//   8ch: FL FR C LFE SL SR RL RR
inline InputLayout detectLayout(int channels) {
  switch (channels) {
    case 1: return InputLayout::Mono;
    case 2: return InputLayout::Stereo;
    case 6: return InputLayout::Surround51;
    case 8: return InputLayout::Surround71;
    default: return InputLayout::DownmixStereo;
  }
}

inline const char* layoutLabel(InputLayout layout) {
  switch (layout) {
    case InputLayout::Mono: return "Mono";
    case InputLayout::Stereo: return "Stereo 2.0 -> 7.1.4";
    case InputLayout::Surround51: return "5.1 -> 7.1.4";
    case InputLayout::Surround71: return "7.1 -> 7.1.4";
    case InputLayout::DownmixStereo: return "Multi-channel -> 7.1.4";
  }
  return "Unknown";
}

// Upmix `frames` interleaved input frames (inputChannels wide) into the
// 12 planar speaker buffers. Every output pointer must be non-null and
// valid for `frames` samples. Pure per-sample math: safe to reason about
// for the audio thread (no allocation, bounded loops).
inline void upmixBlock(InputLayout layout, const float* interleaved,
                       int inputChannels, std::size_t frames,
                       float* const* speakerOutputs) {
  if (interleaved == nullptr || speakerOutputs == nullptr || inputChannels < 1) return;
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
  if (!fl || !fr || !c || !lfe || !sl || !sr || !rl || !rr || !tfl || !tfr || !trl || !trr) return;

  const float kInvSqrt2 = 0.70710678f;

  switch (layout) {
    case InputLayout::Stereo:
    case InputLayout::Mono:
    case InputLayout::DownmixStereo: {
      // Mid/Side ambience extraction (dsp-core StereoUpmixer coefficients).
      // Mono and generic multi-channel inputs are folded to L/R first.
      for (std::size_t i = 0; i < frames; ++i) {
        float l, r;
        if (layout == InputLayout::Mono) {
          l = r = interleaved[i * static_cast<std::size_t>(inputChannels)] * kInvSqrt2;
        } else if (layout == InputLayout::DownmixStereo) {
          l = interleaved[i * static_cast<std::size_t>(inputChannels)];
          r = inputChannels > 1
                  ? interleaved[i * static_cast<std::size_t>(inputChannels) + 1]
                  : l;
        } else {
          l = interleaved[i * 2];
          r = interleaved[i * 2 + 1];
        }
        const float mid = (l + r) * 0.5f;
        const float side = (l - r) * 0.5f;
        // Transparency-first staging (v5): the fronts carry the dry
        // recording untouched. The synthesised centre is only a gentle
        // anchor (the phantom centre from FL/FR already images
        // perfectly in headphones; a hot C combs against them). No
        // synthetic LFE: the fronts already carry the bass, and a
        // full-band mid copy routed direct-to-ear only adds harshness.
        // Derived surrounds/heights are band-shaped by the
        // SurroundConditioner, so they can run a little hotter in-band
        // without muddying the front image.
        const float ambient = side * 0.62f;
        fl[i] = l;
        fr[i] = r;
        c[i] = mid * 0.70f;
        lfe[i] = 0.0f;
        sl[i] = ambient;
        sr[i] = -ambient;
        rl[i] = ambient * 0.66f;
        rr[i] = -ambient * 0.66f;
        tfl[i] = (mid * 0.12f + side * 0.17f) * kInvSqrt2;
        tfr[i] = (mid * 0.12f - side * 0.17f) * kInvSqrt2;
        trl[i] = (mid * 0.08f + side * 0.13f) * kInvSqrt2;
        trr[i] = (mid * 0.08f - side * 0.13f) * kInvSqrt2;
      }
      break;
    }
    case InputLayout::Surround51: {
      // Discrete bed channels map 1:1. Rear pair and heights are derived
      // (5.1 content carries no rear/height channels of its own).
      for (std::size_t i = 0; i < frames; ++i) {
        const float* f = interleaved + i * 6;
        fl[i] = f[0];
        fr[i] = f[1];
        c[i] = f[2];
        lfe[i] = f[3];
        sl[i] = f[4];
        sr[i] = f[5];
        rl[i] = f[4] * 0.34f;
        rr[i] = f[5] * 0.34f;
        tfl[i] = (f[0] * 0.26f + f[2] * 0.12f) * kInvSqrt2;
        tfr[i] = (f[1] * 0.26f + f[2] * 0.12f) * kInvSqrt2;
        trl[i] = f[4] * 0.20f;
        trr[i] = f[5] * 0.20f;
      }
      break;
    }
    case InputLayout::Surround71: {
      // Full discrete 7.1 bed; only the height layer is synthesised.
      for (std::size_t i = 0; i < frames; ++i) {
        const float* f = interleaved + i * 8;
        fl[i] = f[0];
        fr[i] = f[1];
        c[i] = f[2];
        lfe[i] = f[3];
        sl[i] = f[4];
        sr[i] = f[5];
        rl[i] = f[6];
        rr[i] = f[7];
        tfl[i] = (f[0] * 0.26f + f[2] * 0.12f) * kInvSqrt2;
        tfr[i] = (f[1] * 0.26f + f[2] * 0.12f) * kInvSqrt2;
        trl[i] = (f[6] * 0.26f + f[4] * 0.10f) * kInvSqrt2;
        trr[i] = (f[7] * 0.26f + f[5] * 0.10f) * kInvSqrt2;
      }
      break;
    }
  }
}

}  // namespace spatial
