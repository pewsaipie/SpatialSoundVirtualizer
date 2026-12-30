#pragma once

// HrtfBank: multi-speaker binaural convolution shared between the 11
// non-LFE virtual speakers and the two ears.
//
// Strategy (frequency-domain accumulation, "fast convolution"):
//   - Fixed 512-sample blocks, 1024-point real FFTs (KissFFT).
//   - Each speaker block is FFT'd once, multiplied by that speaker's
//     pre-computed left/right HRTF spectra and accumulated into two
//     stereo sums, so each block costs 11 forward FFTs + 2 inverse FFTs
//     regardless of speaker count.
//   - Overlap-add: the second half of each inverse FFT becomes the tail
//     added to the next block. IRs are truncated/padded to 512 taps, so
//     one partition covers the full response with no extra latency
//     beyond the block itself.
//   - LFE bypasses convolution entirely and is added sample-wise.
//
// Real-time contract (see AGENTS.md): prepare()/setSpeakerIr() run on
// the control thread and own every allocation. processBlock() is the
// audio-thread entry point: zero allocation, bounded loops, no locks,
// no logging, no exceptions.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "kiss_fft.h"
#include "kiss_fftr.h"

namespace spatial {

class HrtfBank {
 public:
  static constexpr int kBlockSize = 512;
  static constexpr int kFftSize = 1024;
  static constexpr int kBins = kFftSize / 2 + 1;  // 513 half-spectrum bins
  static constexpr int kMaxIrTaps = kBlockSize;   // single-partition limit
  // Non-LFE speakers in SpeakerLayout order (FL..TRR without LFE).
  static constexpr int kSpeakers = 11;

  HrtfBank() = default;
  ~HrtfBank();
  HrtfBank(const HrtfBank&) = delete;
  HrtfBank& operator=(const HrtfBank&) = delete;

  // Control thread only. Allocates FFT plans and all work buffers for
  // the given engine sample rate. Speaker spectra are zeroed; call
  // setSpeakerIr()/setSpeakerIdentity() for every speaker afterwards.
  bool prepare(int sampleRate);

  int sampleRate() const { return sampleRate_; }
  bool prepared() const { return prepared_; }

  // Control thread only. Installs one speaker's stereo IR. The IR is
  // linearly resampled from irSampleRate to the prepared rate when the
  // rates differ, truncated to kMaxIrTaps, and transformed once into
  // the stored frequency response (pre-scaled by 1/kFftSize to cancel
  // KissFFT's unscaled inverse transform).
  // speakerIndex: 0..kSpeakers-1 in non-LFE layout order
  // (FL, FR, C, SL, SR, RL, RR, TFL, TFR, TRL, TRR).
  void setSpeakerIr(int speakerIndex, const float* leftIr, const float* rightIr,
                    int length, int irSampleRate);

  // Control thread only. Fallback used when no measured IR is available:
  // a single unit tap, i.e. the speaker passes through dry at its mate
  // position in the mix.
  void setSpeakerIdentity(int speakerIndex);

  // Audio thread. Consumes one 512-frame block per speaker (planar,
  // exactly kBlockSize samples) plus the LFE block (may be nullptr) and
  // writes 512 stereo frames. Output gains are NOT normalised: callers
  // own headroom (see the engine's master gain).
  void processBlock(const float* const* speakerInputs, const float* lfe,
                    float* outLeft, float* outRight) noexcept;

  // Audio thread (via the engine's reset handshake) or control thread
  // while the stream is stopped. Clears overlap tails and spectra sums.
  void reset() noexcept;

 private:
  void computeSpectrum(const float* ir, int length, int irSampleRate,
                       kiss_fft_cpx* spectrumOut);

  int sampleRate_ = 0;
  bool prepared_ = false;

  kiss_fftr_cfg forwardCfg_ = nullptr;
  kiss_fftr_cfg inverseCfg_ = nullptr;

  // Pre-computed HRTF responses: [speaker][ear][bin], scaled by 1/kFftSize.
  std::vector<kiss_fft_cpx> hrtfSpectra_;  // kSpeakers * 2 * kBins

  // Work buffers — allocated in prepare(), touched only by processBlock().
  std::vector<float> timeBuffer_;        // kFftSize scratch (forward input)
  std::vector<kiss_fft_cpx> freqBuffer_; // kBins per-speaker scratch
  std::vector<kiss_fft_cpx> sumLeft_;    // kBins accumulator
  std::vector<kiss_fft_cpx> sumRight_;   // kBins accumulator
  std::vector<float> outTimeLeft_;       // kFftSize inverse output
  std::vector<float> outTimeRight_;      // kFftSize inverse output
  std::array<float, kBlockSize> overlapLeft_{};
  std::array<float, kBlockSize> overlapRight_{};
  std::array<float, kMaxIrTaps> resampleBuffer_{};

  std::vector<float> timeScratch_;  // kFftSize, IR transform input
};

}  // namespace spatial
