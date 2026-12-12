#pragma once
#include <atomic>
#include <cstddef>
namespace openatmos {
// Immediate-attack, smoothed-release peak limiter. Threshold defaults to -0.5 dBFS.
class Limiter {
public:
  bool prepare(double sampleRate, std::size_t maxBlockSize) noexcept;
  void setThresholdDb(float db) noexcept;
  void processBlock(float* const* channels, std::size_t channelCount, std::size_t frames) noexcept;
private:
  std::atomic<float> threshold_{0.9440609f};
  float gain_ = 1.0f, releaseCoeff_ = 0.0f;
};
} // namespace openatmos
