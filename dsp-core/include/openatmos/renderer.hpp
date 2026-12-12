#pragma once
#include "openatmos/convolution.hpp"
#include "openatmos/limiter.hpp"
#include "openatmos/room.hpp"
#include "openatmos/types.hpp"
#include "openatmos/upmixer.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <vector>
namespace openatmos {
// Stereo-in / binaural-out renderer. Twelve speaker-to-ear FIRs are preallocated in prepare().
// setHrtf is control-thread only. The bundled download helper supplies an optional MIT KEMAR SOFA.
class Renderer {
public:
  bool prepare(const PrepareConfig& config);
  void setBypass(bool bypass) noexcept { bypass_.store(bypass, std::memory_order_relaxed); }
  // Control-thread only. Optional error output distinguishes missing support, parser errors, and tap limits.
  bool loadSofa(const char* path, char* errorMessage = nullptr, std::size_t errorCapacity = 0);
  void processBlock(const StereoBlock& block) noexcept;
  std::size_t latencySamples() const noexcept { return 0; }
private:
  std::size_t maxBlock_ = 0, hrtfTaps_ = 0;
  float sampleRate_ = 48000.0f;
  StereoUpmixer upmixer_;
  RoomEngine room_;
  Limiter limiter_;
  std::array<PartitionedConvolver, kSpeakerCount * 2> convolvers_;
  std::array<std::vector<float>, kSpeakerCount> speakerBuffers_;
  std::array<std::vector<float>, 2> earBuffers_;
  std::vector<float> convolutionScratch_;
  std::vector<float*> channelPtrs_;
  std::atomic<bool> bypass_{false};
};
} // namespace openatmos
