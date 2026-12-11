#pragma once
#include "openatmos/fft.hpp"
#include <complex>
#include <cstddef>
#include <vector>
namespace openatmos {
// Uniform partitioned overlap-add FIR. Prepare and setImpulseResponse are control-thread only.
// processBlock supports up to the configured block size, retaining exactly the convolution tail.
class PartitionedConvolver {
public:
  bool prepare(std::size_t maxBlockSize, std::size_t impulseLength);
  bool setImpulseResponse(const float* ir, std::size_t length);
  void reset() noexcept;
  void processBlock(const float* input, float* output, std::size_t frames) noexcept;
private:
  std::size_t maxBlock_ = 0, fftSize_ = 0, irLength_ = 0;
  FftPlan plan_;
  std::vector<std::complex<float>> spectrum_, filterSpectrum_, scratch_;
  std::vector<float> history_, ir_;
};
} // namespace openatmos
