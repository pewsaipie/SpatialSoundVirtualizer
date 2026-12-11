#pragma once
#include <complex>
#include <cstddef>
#include <vector>
namespace openatmos {
// Iterative radix-2 FFT. Construct off the audio thread; execute uses prepared storage only.
class FftPlan {
public:
  bool prepare(std::size_t size);
  void transform(std::complex<float>* data, bool inverse) const noexcept;
  std::size_t size() const noexcept { return size_; }
private:
  std::size_t size_ = 0;
  std::vector<std::size_t> bitReverse_;
  std::vector<std::complex<float>> roots_;
};
} // namespace openatmos
