#include "HrtfBank.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace spatial {

HrtfBank::~HrtfBank() {
  // kiss_fftr_alloc with mem=nullptr mallocs internally; free() is its pair.
  if (forwardCfg_ != nullptr) std::free(forwardCfg_);
  if (inverseCfg_ != nullptr) std::free(inverseCfg_);
}

bool HrtfBank::prepare(int sampleRate) {
  if (sampleRate <= 0) return false;

  if (forwardCfg_ != nullptr) {
    std::free(forwardCfg_);
    forwardCfg_ = nullptr;
  }
  if (inverseCfg_ != nullptr) {
    std::free(inverseCfg_);
    inverseCfg_ = nullptr;
  }
  forwardCfg_ = kiss_fftr_alloc(kFftSize, 0, nullptr, nullptr);
  inverseCfg_ = kiss_fftr_alloc(kFftSize, 1, nullptr, nullptr);
  if (forwardCfg_ == nullptr || inverseCfg_ == nullptr) return false;

  const std::size_t spectraCount =
      static_cast<std::size_t>(kSpeakers) * 2 * kBins;
  hrtfSpectra_.assign(spectraCount, kiss_fft_cpx{0.0f, 0.0f});
  timeBuffer_.assign(kFftSize, 0.0f);
  freqBuffer_.assign(kBins, kiss_fft_cpx{0.0f, 0.0f});
  sumLeft_.assign(kBins, kiss_fft_cpx{0.0f, 0.0f});
  sumRight_.assign(kBins, kiss_fft_cpx{0.0f, 0.0f});
  outTimeLeft_.assign(kFftSize, 0.0f);
  outTimeRight_.assign(kFftSize, 0.0f);
  timeScratch_.assign(kFftSize, 0.0f);
  overlapLeft_.fill(0.0f);
  overlapRight_.fill(0.0f);

  sampleRate_ = sampleRate;
  prepared_ = true;
  return true;
}

namespace {

// Kaiser window via the I0 Bessel series (IR preparation only; runs
// once per load on a control thread, so cost is irrelevant).
double irBesselI0(double x) {
  double total = 1.0;
  double term = 1.0;
  const double xx = (x * x) / 4.0;
  for (int k = 1; k < 40; ++k) {
    term *= xx / (static_cast<double>(k) * static_cast<double>(k));
    total += term;
    if (term < 1e-15) break;
  }
  return total;
}

double irKaiserWindow(double beta, double i0beta, double r) {
  if (r >= 1.0) return 0.0;
  return irBesselI0(beta * std::sqrt(1.0 - r * r)) / i0beta;
}

}  // namespace

void HrtfBank::computeSpectrum(const float* ir, int length, int irSampleRate,
                               kiss_fft_cpx* spectrumOut) {
  // Resample with a windowed-sinc interpolator (Kaiser beta 8.6, 32
  // taps in scaled units; anti-aliased when downsampling) and
  // truncate to kMaxIrTaps taps. The previous linear interpolation
  // aliased and dulled the IRs whenever the device rate differed
  // from the 48 kHz asset rate — audible as grain. Each output tap
  // is DC-normalised by its kernel weight sum, so DC gain stays
  // exact even at the buffer edges.
  const int srcLength = std::max(0, length);
  std::fill(resampleBuffer_.begin(), resampleBuffer_.end(), 0.0f);
  if (ir != nullptr && srcLength > 0 && irSampleRate > 0 && sampleRate_ > 0) {
    if (irSampleRate == sampleRate_) {
      const int n = std::min(srcLength, kMaxIrTaps);
      std::copy(ir, ir + n, resampleBuffer_.begin());
    } else {
      const double ratio = static_cast<double>(irSampleRate) /
                           static_cast<double>(sampleRate_);
      const double fc = std::min(1.0, 1.0 / ratio);  // anti-alias scale
      constexpr double kBeta = 8.6;
      constexpr int kHalfLen = 16;  // scaled units
      const double i0beta = irBesselI0(kBeta);
      const double radius = kHalfLen / fc;  // source samples
      constexpr double kPi = 3.14159265358979323846;
      for (int i = 0; i < kMaxIrTaps; ++i) {
        const double pos = i * ratio;
        const int lo =
            std::max(0, static_cast<int>(std::ceil(pos - radius)));
        const int hi = std::min(
            srcLength - 1, static_cast<int>(std::floor(pos + radius)));
        if (lo > hi) break;
        double sum = 0.0;
        double wsum = 0.0;
        for (int k = lo; k <= hi; ++k) {
          const double t = (pos - k) * fc;
          double s = (std::abs(t) < 1e-9)
                         ? 1.0
                         : std::sin(kPi * t) / (kPi * t);
          s *= irKaiserWindow(kBeta, i0beta, std::abs(t) / kHalfLen);
          sum += ir[k] * s;
          wsum += s;
        }
        if (wsum != 0.0) {
          resampleBuffer_[static_cast<std::size_t>(i)] =
              static_cast<float>(sum / wsum);
        }
      }
    }
  }

  // Zero-pad to kFftSize and transform. The 1/kFftSize factor folds in
  // KissFFT's unscaled inverse, so processBlock() needs no extra scaling.
  std::fill(timeScratch_.begin(), timeScratch_.end(), 0.0f);
  std::copy(resampleBuffer_.begin(), resampleBuffer_.end(),
            timeScratch_.begin());
  kiss_fftr(forwardCfg_, timeScratch_.data(), spectrumOut);
  const float scale = 1.0f / static_cast<float>(kFftSize);
  for (int b = 0; b < kBins; ++b) {
    spectrumOut[b].r *= scale;
    spectrumOut[b].i *= scale;
  }
}

void HrtfBank::setSpeakerIr(int speakerIndex, const float* leftIr,
                            const float* rightIr, int length,
                            int irSampleRate) {
  if (!prepared_ || speakerIndex < 0 || speakerIndex >= kSpeakers) return;
  kiss_fft_cpx* leftSpec =
      hrtfSpectra_.data() +
      (static_cast<std::size_t>(speakerIndex) * 2 + 0) * kBins;
  kiss_fft_cpx* rightSpec =
      hrtfSpectra_.data() +
      (static_cast<std::size_t>(speakerIndex) * 2 + 1) * kBins;
  computeSpectrum(leftIr, length, irSampleRate, leftSpec);
  computeSpectrum(rightIr, length, irSampleRate, rightSpec);
}

void HrtfBank::setSpeakerIdentity(int speakerIndex) {
  if (!prepared_ || speakerIndex < 0 || speakerIndex >= kSpeakers) return;
  const float delta[1] = {1.0f};
  setSpeakerIr(speakerIndex, delta, delta, 1, sampleRate_);
}

void HrtfBank::reset() noexcept {
  overlapLeft_.fill(0.0f);
  overlapRight_.fill(0.0f);
  std::fill(sumLeft_.begin(), sumLeft_.end(), kiss_fft_cpx{0.0f, 0.0f});
  std::fill(sumRight_.begin(), sumRight_.end(), kiss_fft_cpx{0.0f, 0.0f});
  std::fill(freqBuffer_.begin(), freqBuffer_.end(), kiss_fft_cpx{0.0f, 0.0f});
}

void HrtfBank::processBlock(const float* const* speakerInputs,
                            const float* lfe, float* outLeft,
                            float* outRight) noexcept {
  if (!prepared_ || speakerInputs == nullptr || outLeft == nullptr ||
      outRight == nullptr) {
    return;
  }

  std::fill(sumLeft_.begin(), sumLeft_.end(), kiss_fft_cpx{0.0f, 0.0f});
  std::fill(sumRight_.begin(), sumRight_.end(), kiss_fft_cpx{0.0f, 0.0f});

  // Accumulate every speaker into the two ear spectra.
  for (int s = 0; s < kSpeakers; ++s) {
    const float* input = speakerInputs[s];
    if (input == nullptr) continue;

    std::copy(input, input + kBlockSize, timeBuffer_.begin());
    std::fill(timeBuffer_.begin() + kBlockSize, timeBuffer_.end(), 0.0f);
    kiss_fftr(forwardCfg_, timeBuffer_.data(), freqBuffer_.data());

    const kiss_fft_cpx* leftSpec =
        hrtfSpectra_.data() + (static_cast<std::size_t>(s) * 2 + 0) * kBins;
    const kiss_fft_cpx* rightSpec =
        hrtfSpectra_.data() + (static_cast<std::size_t>(s) * 2 + 1) * kBins;
    for (int b = 0; b < kBins; ++b) {
      const float inR = freqBuffer_[static_cast<std::size_t>(b)].r;
      const float inI = freqBuffer_[static_cast<std::size_t>(b)].i;
      kiss_fft_cpx& accL = sumLeft_[static_cast<std::size_t>(b)];
      kiss_fft_cpx& accR = sumRight_[static_cast<std::size_t>(b)];
      accL.r += inR * leftSpec[b].r - inI * leftSpec[b].i;
      accL.i += inR * leftSpec[b].i + inI * leftSpec[b].r;
      accR.r += inR * rightSpec[b].r - inI * rightSpec[b].i;
      accR.i += inR * rightSpec[b].i + inI * rightSpec[b].r;
    }
  }

  // Exactly two inverse transforms per block, then overlap-add.
  kiss_fftri(inverseCfg_, sumLeft_.data(), outTimeLeft_.data());
  kiss_fftri(inverseCfg_, sumRight_.data(), outTimeRight_.data());

  for (int i = 0; i < kBlockSize; ++i) {
    const std::size_t idx = static_cast<std::size_t>(i);
    outLeft[idx] = outTimeLeft_[idx] + overlapLeft_[idx];
    outRight[idx] = outTimeRight_[idx] + overlapRight_[idx];
    overlapLeft_[idx] = outTimeLeft_[idx + kBlockSize];
    overlapRight_[idx] = outTimeRight_[idx + kBlockSize];
  }

  // LFE bypasses the HRTF and lands equally in both ears.
  if (lfe != nullptr) {
    for (int i = 0; i < kBlockSize; ++i) {
      const std::size_t idx = static_cast<std::size_t>(i);
      outLeft[idx] += lfe[idx];
      outRight[idx] += lfe[idx];
    }
  }
}

}  // namespace spatial
