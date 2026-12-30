#pragma once

// Container sniffing + codec-aware processing dose for lossy sources.
//
// The engine decodes FLAC itself (dr_flac, bit-identical path) and
// everything else through Android MediaCodec. This header decides
// which path a file taking: magic-byte sniffing for the common
// containers (fLaC / ID3+MP3 frames / ADTS AAC / MP4 / Matroska),
// and the "lossy dose" applied to the surround synthesis when the
// source is lossy.
//
// Why a dose at all: decorrelation, allpass diffusion and a long
// feedback-comb room smear lossy artifacts (pre-echo, joint-stereo
// HF smearing, quantization noise) across channels, where they
// become more audible than in the dry decode. Real upmixers tame
// the synthesised ambience on compressed material. The dose scales
// (a) the diffuseness steer in SteeredUpmixer and (b) the generated
// room wet level: FLAC = 1.0 (untouched), lossy sources scale down
// by bitrate tier. The front bed and discrete channels are never
// touched — identity protection applies to every source type.

#include <cstddef>
#include <cstdint>
#include <string>

namespace spatial {

enum class ContainerKind { Unknown, Flac, Mp3, AacAdts, Mp4, Matroska };

// Magic-byte classification of the first bytes of a file. Pure and
// allocation-free (control thread, once per load).
inline ContainerKind sniffContainer(const uint8_t* data,
                                    std::size_t size) noexcept {
  if (data == nullptr || size < 4) return ContainerKind::Unknown;
  if (data[0] == 'f' && data[1] == 'L' && data[2] == 'a' && data[3] == 'C')
    return ContainerKind::Flac;
  if (size >= 3 && data[0] == 'I' && data[1] == 'D' && data[2] == '3')
    return ContainerKind::Mp3;
  if (size >= 8 && data[4] == 'f' && data[5] == 't' && data[6] == 'y' &&
      data[7] == 'p')
    return ContainerKind::Mp4;
  if (data[0] == 0x1A && data[1] == 0x45 && data[2] == 0xDF && data[3] == 0xA3)
    return ContainerKind::Matroska;
  if (data[0] == 0xFF && size >= 2) {
    // ADTS: 12-bit syncword, then ID bit, layer bits 00, protection
    // bit — byte1 & 0xF6 == 0xF0. MP3 frames can share the top bits
    // (e.g. 0xFB) but keep a nonzero layer field, so test ADTS first.
    if ((data[1] & 0xF6) == 0xF0) return ContainerKind::AacAdts;
    if ((data[1] & 0xE0) == 0xE0) return ContainerKind::Mp3;
  }
  return ContainerKind::Unknown;
}

// Surround-synthesis dose for a decoded source: 1.0 = full dose
// (FLAC), lower = tamer ambience synthesis (lossy). Unknown bitrate
// (common for Opus/WebM) gets a mid dose.
inline float lossyFactorFor(const std::string& mime,
                            int bitRateBps) noexcept {
  if (mime.rfind("audio/flac", 0) == 0 || mime.rfind("audio/x-flac", 0) == 0)
    return 1.0f;
  if (bitRateBps >= 192000) return 0.85f;
  if (bitRateBps >= 128000) return 0.75f;
  if (bitRateBps > 0) return 0.65f;
  return 0.80f;
}

}  // namespace spatial
