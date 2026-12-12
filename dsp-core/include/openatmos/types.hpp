#pragma once
#include <cstddef>
#include <cstdint>

namespace openatmos {
constexpr std::size_t kSpeakerCount = 12;
enum class Speaker : std::size_t { Left, Right, Center, Lfe, LeftSurround, RightSurround, LeftRear, RightRear, TopFrontLeft, TopFrontRight, TopRearLeft, TopRearRight };
enum class InputLayout : std::uint8_t { Stereo, Surround51, Surround71 };
struct PrepareConfig { double sampleRate = 48000.0; std::size_t maxBlockSize = 512; std::size_t hrtfTaps = 128; };
struct StereoBlock { const float* left = nullptr; const float* right = nullptr; float* outLeft = nullptr; float* outRight = nullptr; std::size_t frames = 0; };
} // namespace openatmos
