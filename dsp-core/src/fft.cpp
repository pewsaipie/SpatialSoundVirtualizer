#include "openatmos/fft.hpp"
#include <cmath>
#include <limits>
namespace openatmos {
bool FftPlan::prepare(std::size_t n) {
  if (n < 2 || (n & (n - 1)) != 0) return false;
  size_ = n; bitReverse_.resize(n); roots_.resize(n / 2);
  std::size_t bits = 0; for (auto v = n; v > 1; v >>= 1U) ++bits;
  for (std::size_t i = 0; i < n; ++i) {
    std::size_t x = i, r = 0;
    for (std::size_t b = 0; b < bits; ++b) { r = (r << 1U) | (x & 1U); x >>= 1U; }
    bitReverse_[i] = r;
  }
  constexpr double pi = 3.14159265358979323846;
  for (std::size_t i = 0; i < n / 2; ++i) {
    const double angle = -2.0 * pi * static_cast<double>(i) / static_cast<double>(n);
    roots_[i] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
  }
  return true;
}
void FftPlan::transform(std::complex<float>* data, bool inverse) const noexcept {
  for (std::size_t i = 0; i < size_; ++i) if (i < bitReverse_[i]) std::swap(data[i], data[bitReverse_[i]]);
  for (std::size_t len = 2; len <= size_; len <<= 1U) {
    const std::size_t half = len / 2, stride = size_ / len;
    for (std::size_t base = 0; base < size_; base += len)
      for (std::size_t j = 0; j < half; ++j) {
        auto w = roots_[j * stride]; if (inverse) w = std::conj(w);
        const auto u = data[base + j], v = data[base + j + half] * w;
        data[base + j] = u + v; data[base + j + half] = u - v;
      }
  }
  if (inverse) { const float inv = 1.0f / static_cast<float>(size_); for (std::size_t i = 0; i < size_; ++i) data[i] *= inv; }
}
} // namespace openatmos
