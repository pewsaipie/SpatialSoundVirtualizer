#pragma once

// SpatialEngine: owns the whole playback pipeline.
//
//   SAF fd --fdopen--> dr_flac / MediaCodec (decode thread)
//        --interleaved float frames--> SPSC ring buffer
//        --Oboe onAudioReady (this class)--> adaptive upmix to 12
//        planar speaker buffers --> HrtfBank (512-frame blocks)
//        --> stereo float output via a staging FIFO that adapts the
//            fixed convolution blocks to Oboe's variable callback sizes.
//
// Threading: the decode thread only touches the decoder (dr_flac or
// MediaCodec) and the ring buffer producer side. The audio callback only touches prepared buffers and
// atomics. Everything that allocates runs on the control thread before
// the stream starts (see AGENTS.md for the repo-wide contract).

#include <android/asset_manager.h>
#include <oboe/Oboe.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "HrtfBank.h"
#include "Resampler.h"
#include "PeakLimiter.h"
#include "GeneratedRoomAmbience.h"
#include "SteeredUpmixer.h"
#include "SurroundConditioner.h"
#include "RingBuffer.h"
#include "SpeakerLayout.h"

// dr_flac.h is included with declarations only; SpatialFlacEngine.cpp
// (the sole includer of this header) defines DR_FLAC_IMPLEMENTATION /
// DR_WAV_IMPLEMENTATION before including it, so the implementation is
// compiled exactly once.
#include "dr_flac.h"

namespace spatial {

class SpatialEngine : public oboe::AudioStreamCallback {
 public:
  SpatialEngine();
  ~SpatialEngine() override;

  SpatialEngine(const SpatialEngine&) = delete;
  SpatialEngine& operator=(const SpatialEngine&) = delete;

  // Control thread. Loads the 11 bundled HRTF WAVs from assets/hrtf/
  // via AAssetManager + dr_wav. Falls back to identity IRs per speaker
  // when an asset is missing, so playback never depends on the assets.
  // (LossyProfile.h: container sniffing + codec-aware dose.)
  bool init(AAssetManager* assetManager);

  // Control thread. Takes ownership of `fd` in all outcomes (closes it
  // on failure, hands it to the decoder on success). Stops any current
  // playback, opens the FLAC stream, prepares the convolver for the
  // file's sample rate, opens the Oboe stream and starts decoding.
  // The stream is left paused at frame 0; call play().
  bool loadFile(int fd);

  void play();
  void pause();
  void stop();  // pause + seek to 0

  // Surround on/off (control thread): gates every derived
  // surround/height channel and the room layer. The synthesised
  // centre fill is deliberately not gated (see
  // SurroundConditioner.h). Lossy sources additionally scale the
  // room/steering dose via lossyFactor_ (see LossyProfile.h).
  void setSurroundEnabled(bool enabled) {
    surroundOn_.store(enabled, std::memory_order_relaxed);
    applySurroundState();
  }
  void applySurroundState() {
    const bool on = surroundOn_.load(std::memory_order_relaxed);
    conditioner_.setMix(on ? 1.0f : 0.0f);
    ambience_.setMix(on ? lossyFactor_ : 0.0f);
    steeredUpmix_.setLossyFactor(lossyFactor_);
  }
  bool surroundEnabled() const { return conditioner_.mix() > 0.5f; }

  // Control thread. The seek is executed asynchronously by the decode
  // thread; the audio callback resets its staging + convolver tails.
  void seekToFrame(std::int64_t frame);


  std::int64_t positionFrames() const {
    return positionFrames_.load(std::memory_order_relaxed);
  }
  std::int64_t durationFrames() const { return durationFrames_; }
  int channels() const { return channels_; }
  // Stream-rate domain: position/duration/sampleRate are all in
  // device-native stream frames so the UI converts consistently.
  int sampleRate() const { return streamRate_; }
  int fileSampleRate() const { return fileSampleRate_; }
  const char* layoutName() const { return layoutLabel(layout_); }
  bool isPlaying() const { return playing_.load(std::memory_order_relaxed); }
  bool isFinished() const { return finished_.load(std::memory_order_relaxed); }
  bool hasFile() const { return flac_ != nullptr || codec_ != nullptr; }
  std::int32_t xRunCount() const {
    if (stream_ == nullptr) return 0;
    // Oboe 1.9: getXRunCount() wraps the count in a ResultWithValue
    // accessed via value() (0 when the stream query fails).
    return stream_->getXRunCount().value();
  }

  void release();

  // oboe::AudioStreamCallback -------------------------------------------------
  // Oboe 1.9: the data callback receives the concrete AudioStream*, and
  // the old onErrorBeforeRestart/onErrorAfterRestart virtuals are gone.
  oboe::DataCallbackResult onAudioReady(oboe::AudioStream* stream,
                                        void* audioData,
                                        int32_t numFrames) override;

 private:
  static constexpr std::size_t kRingFrames = 65536;  // ~1.4 s at 48 kHz
  static constexpr std::size_t kDecodeChunkFrames = 2048;
  static constexpr int kEofFlushBlocks = 2;  // let HRTF tails ring out

  struct RawIr {
    std::vector<float> left;
    std::vector<float> right;
    int sampleRate = 0;
  };

  bool loadHrtfAssets();
  bool applyImpulseResponses(int rate);
  bool openStream();
  void closeStream();
  void closeCurrentFile();
  void decodeLoop();
  void decodeLoopFlac();
  void decodeLoopCodec();
  bool openWithMediaCodec(int fd);
  void closeDecoder();
  // Audio thread. Produces one 512-frame stereo block into the staging
  // buffers; returns false when the input is exhausted (after the EOF
  // tail-flush blocks) so the callback can stop the stream.
  bool processNextBlock();

  static std::size_t flacRead(void* userData, void* bufferOut,
                              std::size_t bytesToRead);
  static drflac_bool32 flacSeek(void* userData, int offset,
                                drflac_seek_origin origin);
  static drflac_bool32 flacTell(void* userData, drflac_int64* cursor);

  AAssetManager* assetManager_ = nullptr;
  HrtfBank bank_;
  SurroundConditioner conditioner_;  // derived-channel decorrelation
  PeakLimiter limiter_;            // look-ahead bus limiter (post-trim)
  SteeredUpmixer steeredUpmix_;    // diffuseness-steered stereo upmix
  GeneratedRoomAmbience ambience_;  // generated room reflections
  std::array<RawIr, HrtfBank::kSpeakers> rawIrs_;
  bool hrtfLoaded_ = false;

  std::FILE* file_ = nullptr;
  drflac* flac_ = nullptr;
  int rawFd_ = -1;             // owned fd (MediaCodec path)
  void* extractor_ = nullptr;  // AMediaExtractor* (NDK, .cpp only)
  void* codec_ = nullptr;      // AMediaCodec* (NDK, .cpp only)
  int trackIndex_ = -1;        // selected extractor track (seek)
  std::string codecMime_;      // decoder mime (codec recreation)
  float lossyFactor_ = 1.0f;   // codec-aware dose (1.0 = FLAC)
  std::atomic<bool> surroundOn_{true};
  int channels_ = 0;
  int fileSampleRate_ = 0;  // FLAC stream rate
  int streamRate_ = 0;      // device-native Oboe stream rate
  std::int64_t fileDurationFrames_ = 0;  // file-rate frames
  std::int64_t durationFrames_ = 0;      // stream-rate frames (UI domain)
  InputLayout layout_ = InputLayout::Mono;

  SpscRingBuffer ring_;
  Resampler resampler_;  // decode thread only (prepared in loadFile)
  std::thread decodeThread_;
  std::shared_ptr<oboe::AudioStream> stream_;

  std::atomic<bool> stopDecode_{false};
  std::atomic<bool> decodeEof_{false};
  std::atomic<bool> playing_{false};
  std::atomic<bool> finished_{false};
  std::atomic<std::int64_t> positionFrames_{0};
  // Seek handshake: control thread sets pendingSeek_ + resetRequested_;
  // the decode thread executes the dr_flac seek, the audio callback
  // resets convolver/staging state when it next runs.
  std::atomic<std::int64_t> pendingSeek_{-1};
  std::atomic<std::int64_t> seekBaseFrame_{0};
  std::atomic<bool> resetRequested_{false};

  // Audio-thread-only staging (allocated on the control thread).
  std::array<std::vector<float>, kSpeakerCount> speakerBuffers_;
  float* speakerPtrs_[kSpeakerCount] = {};
  const float* hrtfInputs_[HrtfBank::kSpeakers] = {};
  std::array<float, HrtfBank::kBlockSize * 8> inputInterleaved_{};
  std::array<float, HrtfBank::kBlockSize> stagingLeft_{};
  std::array<float, HrtfBank::kBlockSize> stagingRight_{};
  int stagingPos_ = HrtfBank::kBlockSize;  // audio thread only
  int eofFlushBlocks_ = 0;                 // audio thread only
};

}  // namespace spatial
