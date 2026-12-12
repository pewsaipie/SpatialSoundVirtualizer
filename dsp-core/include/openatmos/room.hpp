#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <vector>
namespace openatmos {
// Compact 8-line Schroeder/FDN-style diffuse room tail. Control changes are atomic.
class RoomEngine {
public:
  bool prepare(double sampleRate, std::size_t maxBlockSize);
  void setRoomSize(float value) noexcept;
  void setWet(float value) noexcept;
  void processBlock(float* const* channels, std::size_t channelCount, std::size_t frames) noexcept;
  void reset() noexcept;
private:
  std::array<std::vector<float>, 8> delays_;
  std::array<std::size_t, 8> positions_{};
  std::atomic<float> roomSize_{0.35f}, wet_{0.18f};
};
} // namespace openatmos
