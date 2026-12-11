#pragma once
#include "openatmos/types.hpp"
#include <array>
#include <atomic>
namespace openatmos {
// Stereo mid/side-to-7.1.4 distribution. All channels are planar and caller-owned.
class StereoUpmixer {
public:
  void prepare(std::size_t maxBlockSize) noexcept { maxBlock_ = maxBlockSize; }
  void setWidth(float width) noexcept;
  void processBlock(const float* left, const float* right, float* const* outputs, std::size_t frames) noexcept;
private:
  std::size_t maxBlock_ = 0;
  std::atomic<float> width_{1.0f};
};
} // namespace openatmos
