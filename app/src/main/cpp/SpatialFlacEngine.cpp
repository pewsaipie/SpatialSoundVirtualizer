// Single-translation-unit implementations for the vendored decoders.
#define DR_FLAC_IMPLEMENTATION
#define DR_WAV_IMPLEMENTATION

#include "SpatialFlacEngine.h"

#include "LossyProfile.h"

#include "dr_wav.h"

#include <jni.h>
#include <android/asset_manager_jni.h>  // AAssetManager_fromJava()

#include <algorithm>
#include <android/log.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#define LOG_TAG "SpatialFlac"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace spatial {
namespace {

// Bundled HRTF assets, in HrtfBank non-LFE speaker order:
// FL, FR, C, SL, SR, RL, RR, TFL, TFR, TRL, TRR.
const char* const kHrtfAssetPaths[HrtfBank::kSpeakers] = {
    "hrtf/fl.wav", "hrtf/fr.wav", "hrtf/c.wav", "hrtf/sl.wav", "hrtf/sr.wav",
    "hrtf/rl.wav", "hrtf/rr.wav", "hrtf/tfl.wav", "hrtf/tfr.wav",
    "hrtf/trl.wav", "hrtf/trr.wav",
};

struct RawIrData {
  std::vector<float> left;
  std::vector<float> right;
  int sampleRate = 0;
};

// Reads a whole WAV asset into memory and decodes it to deinterleaved
// float IRs with dr_wav. Control-thread only; assets are ~2 KB each.
bool loadAssetWav(AAssetManager* manager, const char* path, RawIrData* out) {
  if (manager == nullptr || path == nullptr || out == nullptr) return false;
  AAsset* asset = AAssetManager_open(manager, path, AASSET_MODE_BUFFER);
  if (asset == nullptr) {
    LOGE("HRTF asset missing: %s", path);
    return false;
  }
  const off_t length = AAsset_getLength(asset);
  if (length <= 0) {
    AAsset_close(asset);
    return false;
  }
  std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
  const int read = AAsset_read(asset, bytes.data(), bytes.size());
  AAsset_close(asset);
  if (read <= 0) return false;

  drwav wav;
  if (!drwav_init_memory(&wav, bytes.data(), bytes.size(), nullptr)) {
    LOGE("dr_wav could not parse: %s", path);
    return false;
  }
  const std::size_t frames = static_cast<std::size_t>(wav.totalPCMFrameCount);
  const std::size_t channels = std::max<std::size_t>(1, wav.channels);
  std::vector<float> pcm(frames * channels);
  const drwav_uint64 decoded = drwav_read_pcm_frames_f32(&wav, frames, pcm.data());
  out->sampleRate = static_cast<int>(wav.sampleRate);
  drwav_uninit(&wav);
  if (decoded == 0 || frames == 0) return false;

  out->left.resize(static_cast<std::size_t>(decoded));
  out->right.resize(static_cast<std::size_t>(decoded));
  for (std::size_t i = 0; i < static_cast<std::size_t>(decoded); ++i) {
    out->left[i] = pcm[i * channels];
    out->right[i] = channels > 1 ? pcm[i * channels + 1] : pcm[i * channels];
  }
  return true;
}

}  // namespace

namespace {
// Fixed master trim, measured for loudness parity with the dry
// file: the upmixed/binaural sum at unity trim runs +3.7 dB (wide
// stereo) to +6.8 dB (mono-bass program) hot, so 0.48 lands typical
// material within ~0.5 dB of the original at the same system
// volume. Rare remaining overshoots are caught sample-accurately
// by the look-ahead PeakLimiter (ceiling 0.90) in the callback —
// not by broadband squash. (No user volume control by design:
// demanding more gain only drove limiting harder, which read as
// grain at high volume.)
constexpr float kMasterGain = 0.52f;
}  // namespace

SpatialEngine::SpatialEngine() = default;

SpatialEngine::~SpatialEngine() { release(); }

// ---------------------------------------------------------------------------
// dr_flac FILE* callbacks
// ---------------------------------------------------------------------------

std::size_t SpatialEngine::flacRead(void* userData, void* bufferOut,
                                    std::size_t bytesToRead) {
  auto* file = static_cast<std::FILE*>(userData);
  if (file == nullptr || bufferOut == nullptr) return 0;
  return std::fread(bufferOut, 1, bytesToRead, file);
}

drflac_bool32 SpatialEngine::flacSeek(void* userData, int offset,
                                      drflac_seek_origin origin) {
  auto* file = static_cast<std::FILE*>(userData);
  if (file == nullptr) return 0;
  int whence = SEEK_SET;
  switch (origin) {
    case DRFLAC_SEEK_CUR:
      whence = SEEK_CUR;
      break;
    case DRFLAC_SEEK_END:
      whence = SEEK_END;
      break;
    case DRFLAC_SEEK_SET:
    default:
      whence = SEEK_SET;
      break;
  }
  return std::fseek(file, offset, whence) == 0 ? 1 : 0;
}

drflac_bool32 SpatialEngine::flacTell(void* userData, drflac_int64* cursor) {
  auto* file = static_cast<std::FILE*>(userData);
  if (file == nullptr || cursor == nullptr) return 0;
  const long pos = std::ftell(file);
  if (pos < 0) return 0;
  *cursor = pos;
  return 1;
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

bool SpatialEngine::init(AAssetManager* assetManager) {
  assetManager_ = assetManager;
  hrtfLoaded_ = loadHrtfAssets();
  LOGI("HRTF assets loaded: %s", hrtfLoaded_ ? "yes" : "no (identity fallback)");
  return applyImpulseResponses(48000);
}

bool SpatialEngine::loadHrtfAssets() {
  bool any = false;
  for (int i = 0; i < HrtfBank::kSpeakers; ++i) {
    RawIrData data;
    if (loadAssetWav(assetManager_, kHrtfAssetPaths[i], &data)) {
      rawIrs_[static_cast<std::size_t>(i)].left = std::move(data.left);
      rawIrs_[static_cast<std::size_t>(i)].right = std::move(data.right);
      rawIrs_[static_cast<std::size_t>(i)].sampleRate = data.sampleRate;
      any = true;
    }
  }
  return any;
}

bool SpatialEngine::applyImpulseResponses(int rate) {
  if (bank_.prepared() && bank_.sampleRate() == rate) return true;
  if (!bank_.prepare(rate)) {
    LOGE("HrtfBank prepare failed for rate %d", rate);
    return false;
  }
  for (int i = 0; i < HrtfBank::kSpeakers; ++i) {
    const RawIr& ir = rawIrs_[static_cast<std::size_t>(i)];
    const int length = static_cast<int>(
        std::min(ir.left.size(), ir.right.size()));
    if (ir.sampleRate > 0 && length > 0) {
      bank_.setSpeakerIr(i, ir.left.data(), ir.right.data(), length,
                         ir.sampleRate);
    } else {
      bank_.setSpeakerIdentity(i);
    }
  }
  return true;
}

bool SpatialEngine::loadFile(int fd) {
  closeCurrentFile();
  if (fd < 0) return false;

  // Sniff the container: FLAC keeps the proven dr_flac path
  // bit-identical; everything else (MP3/AAC/Opus/WebM/M4A) goes
  // through MediaCodec. If the fd cannot be peeked (non-seekable
  // provider), fall back to the FLAC attempt exactly as before.
  uint8_t magic[16] = {};
  const ssize_t sniffed = ::pread(fd, magic, sizeof(magic), 0);
  const ContainerKind kind =
      sniffed > 0 ? sniffContainer(magic, (std::size_t)sniffed)
                  : ContainerKind::Unknown;
  const bool useCodec = sniffed > 0 && kind != ContainerKind::Flac;
  if (useCodec) {
    if (!openWithMediaCodec(fd)) return false;
  } else {
    file_ = fdopen(fd, "rb");
    if (file_ == nullptr) {
      ::close(fd);
      LOGE("fdopen failed for fd %d", fd);
      return false;
    }
    // Large stdio buffer: SAF providers can be slow to service many
    // small reads; one 256 KiB buffer keeps the decode thread ahead
    // of the ring buffer and avoids audible pacing stalls.
    std::setvbuf(file_, nullptr, _IOFBF, 262144);
    flac_ = drflac_open(&SpatialEngine::flacRead, &SpatialEngine::flacSeek,
                        &SpatialEngine::flacTell, file_, nullptr);
    if (flac_ == nullptr) {
      LOGE("drflac_open failed (not a FLAC stream?)");
      std::fclose(file_);
      file_ = nullptr;
      return false;
    }
    channels_ = static_cast<int>(flac_->channels);
    fileSampleRate_ = static_cast<int>(flac_->sampleRate);
    fileDurationFrames_ =
        static_cast<std::int64_t>(flac_->totalPCMFrameCount);
    layout_ = detectLayout(channels_);
    if (fileSampleRate_ <= 0 || channels_ < 1) {
      LOGE("FLAC header invalid: %d ch @ %d Hz", channels_,
           fileSampleRate_);
      closeCurrentFile();
      return false;
    }
  }

  if (!ring_.init(kRingFrames, channels_)) {
    LOGE("ring buffer init failed");
    closeCurrentFile();
    return false;
  }

  // Open the stream at the device-native rate first: the convolver and
  // resampler are prepared for the rate audio actually leaves at.
  if (!openStream()) {
    closeCurrentFile();
    return false;
  }
  if (fileDurationFrames_ > 0 && fileSampleRate_ > 0 && streamRate_ > 0) {
    durationFrames_ =
        fileDurationFrames_ * streamRate_ / fileSampleRate_;  // stream domain
  }
  if (!resampler_.prepare(fileSampleRate_, streamRate_, channels_)) {
    LOGE("resampler prepare failed (%d -> %d Hz)", fileSampleRate_, streamRate_);
    closeCurrentFile();
    return false;
  }
  if (!applyImpulseResponses(streamRate_)) {
    closeCurrentFile();
    return false;
  }
  if (!conditioner_.prepare(streamRate_)) {
    LOGE("surround conditioner prepare failed");
    closeCurrentFile();
    return false;
  }
  // Look-ahead bus limiter at the stream rate. If preparation
  // fails the limiter stays bypassed (process() no-ops) rather
  // than failing playback outright.
  limiter_.prepare(streamRate_);
  // Diffuseness-steered stereo upmix. If preparation fails the
  // engine falls back to the fixed upmix in SpeakerLayout.h.
  steeredUpmix_.prepare(streamRate_);
  ambience_.prepare(streamRate_);
  applySurroundState();  // codec-aware dose for this file (1.0 = FLAC)

  // Planar speaker staging, allocated here (control thread) and only
  // touched by the audio callback afterwards.
  for (auto& buffer : speakerBuffers_) {
    buffer.assign(HrtfBank::kBlockSize, 0.0f);
  }
  for (int i = 0; i < kSpeakerCount; ++i) {
    speakerPtrs_[i] =
        speakerBuffers_[static_cast<std::size_t>(i)].data();
  }
  static const int kHrtfOrder[HrtfBank::kSpeakers] = {
      kSpeakerFL, kSpeakerFR, kSpeakerC,  kSpeakerSL,  kSpeakerSR,
      kSpeakerRL, kSpeakerRR,  kSpeakerTFL, kSpeakerTFR,
      kSpeakerTRL, kSpeakerTRR};
  for (int i = 0; i < HrtfBank::kSpeakers; ++i) {
    hrtfInputs_[i] = speakerPtrs_[kHrtfOrder[i]];
  }

  bank_.reset();
  stagingPos_ = HrtfBank::kBlockSize;
  eofFlushBlocks_ = 0;
  positionFrames_.store(0, std::memory_order_relaxed);

  LOGI("opened file (%s): %d ch @ %d Hz -> stream %d Hz, layout %s, frames %lld",
       flac_ != nullptr ? "flac" : "mediacodec",
       channels_, fileSampleRate_, streamRate_, layoutLabel(layout_),
       static_cast<long long>(fileDurationFrames_));
  stopDecode_.store(false, std::memory_order_relaxed);
  decodeEof_.store(false, std::memory_order_relaxed);
  decodeThread_ = std::thread(&SpatialEngine::decodeLoop, this);
  return true;
}

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

void SpatialEngine::play() {
  if (!hasFile()) return;
  const bool wasFinished = finished_.load(std::memory_order_relaxed);
  if (wasFinished) {
    seekToFrame(0);
  }
  if (stream_ == nullptr) return;
  if (wasFinished ||
      stream_->getState() == oboe::StreamState::Stopped) {
    // The stream ended itself at EOF; reopen rather than trusting a
    // restart of a stopped stream.
    closeStream();
    if (!openStream()) return;
  }
  if (stream_->requestStart() == oboe::Result::OK) {
    playing_.store(true, std::memory_order_relaxed);
  }
}

void SpatialEngine::pause() {
  playing_.store(false, std::memory_order_relaxed);
  if (stream_ != nullptr) {
    stream_->requestPause();
  }
}

void SpatialEngine::stop() {
  pause();
  positionFrames_.store(0, std::memory_order_relaxed);
  seekToFrame(0);
}

void SpatialEngine::seekToFrame(std::int64_t frame) {
  if (!hasFile()) return;
  // `frame` arrives in stream-rate frames (UI domain); the decode
  // thread seeks dr_flac in file-rate frames, so convert here.
  frame = std::max<std::int64_t>(0, frame);
  if (durationFrames_ > 0) {
    frame = std::min(frame, durationFrames_);
  }
  std::int64_t fileFrame = frame;
  if (fileSampleRate_ > 0 && streamRate_ > 0) {
    fileFrame = frame * fileSampleRate_ / streamRate_;
  }
  if (fileDurationFrames_ > 0) {
    fileFrame = std::min(fileFrame, fileDurationFrames_);
  }
  seekBaseFrame_.store(frame, std::memory_order_relaxed);
  pendingSeek_.store(fileFrame, std::memory_order_release);
  resetRequested_.store(true, std::memory_order_release);
  finished_.store(false, std::memory_order_relaxed);
  positionFrames_.store(frame, std::memory_order_relaxed);
}

void SpatialEngine::release() { closeCurrentFile(); }

// ---------------------------------------------------------------------------
// Oboe stream plumbing
// ---------------------------------------------------------------------------

bool SpatialEngine::openStream() {
  if (stream_ != nullptr) return true;
  oboe::AudioStreamBuilder builder;
  builder.setDirection(oboe::Direction::Output);
  builder.setPerformanceMode(oboe::PerformanceMode::LowLatency);
  builder.setSharingMode(oboe::SharingMode::Exclusive);
  builder.setFormat(oboe::AudioFormat::Float);
  builder.setChannelCount(2);
  // No setSampleRate(): open at the device-native rate and resample
  // the file to it on the decode thread. Forcing the file rate on
  // exclusive/direct paths can play at the wrong speed when the
  // hardware rate differs.
  builder.setFramesPerDataCallback(HrtfBank::kBlockSize);
  builder.setCallback(this);
  const oboe::Result result = builder.openStream(stream_);
  if (result != oboe::Result::OK || stream_ == nullptr) {
    LOGE("Oboe openStream failed: %s",
         oboe::convertToText(result));
    stream_.reset();
    return false;
  }
  streamRate_ = stream_->getSampleRate();
  if (streamRate_ <= 0) streamRate_ = fileSampleRate_;
  LOGI("Oboe stream: %d Hz, framesPerBurst %d",
       stream_->getSampleRate(), stream_->getFramesPerBurst());
  return true;
}

void SpatialEngine::closeStream() {
  if (stream_ != nullptr) {
    stream_->stop();
    stream_->close();
    stream_.reset();
  }
}

void SpatialEngine::closeCurrentFile() {
  playing_.store(false, std::memory_order_relaxed);
  closeStream();
  stopDecode_.store(true, std::memory_order_relaxed);
  if (decodeThread_.joinable()) {
    decodeThread_.join();
  }
  if (flac_ != nullptr) {
    drflac_close(flac_);
    flac_ = nullptr;
  }
  closeDecoder();
  if (file_ != nullptr) {
    std::fclose(file_);
    file_ = nullptr;
  }
  stopDecode_.store(false, std::memory_order_relaxed);
  decodeEof_.store(false, std::memory_order_relaxed);
  finished_.store(false, std::memory_order_relaxed);
  pendingSeek_.store(-1, std::memory_order_relaxed);
  resetRequested_.store(false, std::memory_order_relaxed);
  positionFrames_.store(0, std::memory_order_relaxed);
  channels_ = 0;
  fileSampleRate_ = 0;
  streamRate_ = 0;
  fileDurationFrames_ = 0;
  durationFrames_ = 0;
  resampler_.reset();
}

// ---------------------------------------------------------------------------
// Decode thread (producer)
// ---------------------------------------------------------------------------

void SpatialEngine::decodeLoopFlac() {
  const int ch = std::max(1, channels_);
  const int inRate = std::max(1, fileSampleRate_);
  const int outRate = std::max(1, streamRate_);
  const double ratio = static_cast<double>(outRate) / inRate;
  // One input chunk of output, plus slack for the resampler tail at EOF.
  const int outCapFrames =
      static_cast<int>(std::ceil(kDecodeChunkFrames * std::max(ratio, 1.0))) + 4096;
  std::vector<float> chunk(kDecodeChunkFrames *
                           static_cast<std::size_t>(ch));
  std::vector<float> resampled(static_cast<std::size_t>(outCapFrames) * ch);

  auto writeFully = [&](const float* src, int frames) {
    int written = 0;
    while (written < frames &&
           !stopDecode_.load(std::memory_order_relaxed)) {
      if (pendingSeek_.load(std::memory_order_relaxed) >= 0) {
        break;  // drop the rest; seek handled at the top of the loop
      }
      const std::size_t w =
          ring_.write(src + static_cast<std::size_t>(written) * ch,
                      static_cast<std::size_t>(frames - written));
      written += static_cast<int>(w);
      if (w == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  };

  while (!stopDecode_.load(std::memory_order_relaxed)) {
    const std::int64_t seek =
        pendingSeek_.exchange(-1, std::memory_order_acq_rel);
    if (seek >= 0) {
      drflac_seek_to_pcm_frame(flac_, static_cast<drflac_uint64>(seek));
      ring_.drainAll();
      resampler_.reset();  // discard pre-seek samples/history
      decodeEof_.store(false, std::memory_order_relaxed);
      finished_.store(false, std::memory_order_relaxed);
    }


    const drflac_uint64 got = drflac_read_pcm_frames_f32(
        flac_, kDecodeChunkFrames, chunk.data());
    if (got == 0) {
      // Flush the resampler tail so the last file samples reach the
      // ring, then park until a seek or stop so the transport can
      // revive the stream without reopening the file.
      int produced = 0;
      while ((produced = resampler_.flush(resampled.data(), outCapFrames)) > 0) {
        writeFully(resampled.data(), produced);
        if (stopDecode_.load(std::memory_order_relaxed)) break;
      }
      decodeEof_.store(true, std::memory_order_relaxed);
      while (!stopDecode_.load(std::memory_order_relaxed) &&
             pendingSeek_.load(std::memory_order_relaxed) < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      continue;
    }

    // Resample file-rate -> stream-rate, then hand off to the ring.
    const int produced = resampler_.process(
        chunk.data(), static_cast<int>(got), resampled.data(), outCapFrames);
    if (produced > 0) {
      writeFully(resampled.data(), produced);
    }
  }
}

// ---------------------------------------------------------------------------
// MediaCodec path (MP3 / AAC / Opus / WebM / M4A): the decode thread
// pulls compressed samples, decodes to float PCM, and reuses the
// exact resample + ring + writeFully machinery of the FLAC path.
// All NDK objects are owned here; the header only carries void*.
// ---------------------------------------------------------------------------

namespace {

AMediaCodec* asCodec(void* p) { return static_cast<AMediaCodec*>(p); }
AMediaExtractor* asExtractor(void* p) {
  return static_cast<AMediaExtractor*>(p);
}

// Minimal MPEG layer tables for MediaExtractor bitrate estimation
// per-track when the format reports none (MP3 files often lack it).
const int kMpeg1Layer3Bitrates[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
const int kMpeg2Layer3Bitrates[16] = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};

// Estimates the audio bitrate of an MP3 stream from 4 KB of file
// data (first frame header), used only for the lossy dose tiers.
int estimateMp3Bitrate(const uint8_t* data, std::size_t size) noexcept {
  for (std::size_t i = 0; i + 1 < size; ++i) {
    if (data[i] != 0xFF || (data[i + 1] & 0xE0) != 0xE0) continue;
    // MPEG-1 Layer III only (covers essentially all consumer MP3s,
    // including YouTube Music downloads); MPEG-2/2.5 shares the
    // table selection below via the version bits.
    const bool l3 = ((data[i + 1] >> 1) & 0x3) == 1;
    if (!l3) continue;
    const int version = (data[i + 1] >> 3) & 0x3;  // 3=MPEG1, 2, 0=MPEG2.5
    const int brIndex = (data[i + 2] >> 4) & 0xF;
    if (brIndex < 1 || brIndex > 14) continue;
    const int bps = (version == 3 ? kMpeg1Layer3Bitrates[brIndex]
                                  : kMpeg2Layer3Bitrates[brIndex]) *
                    1000;
    if (bps > 0) return bps;
    break;
  }
  return 0;
}

std::int64_t durationUsToFrames(std::int64_t us, int rate) noexcept {
  if (rate <= 0) return 0;
  return us * rate / 1000000;
}

void deleteMediaFormat(AMediaFormat* format) noexcept {
  if (format != nullptr) AMediaFormat_delete(format);
}

void stopAndDeleteCodec(AMediaCodec* codec) noexcept {
  if (codec == nullptr) return;
  AMediaCodec_stop(codec);
  AMediaCodec_delete(codec);
}

}  // namespace

bool SpatialEngine::openWithMediaCodec(int fd) {
  struct stat st {};
  const bool sized = ::fstat(fd, &st) == 0;
  auto* extractor = AMediaExtractor_new();
  if (extractor == nullptr) return false;
  media_status_t status =
      AMediaExtractor_setDataSourceFd(extractor, fd, 0,
                                      sized ? st.st_size : INT64_MAX);
  if (status != AMEDIA_OK) {
    LOGE("AMediaExtractor_setDataSourceFd failed: %d", (int)status);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  const int trackCount = AMediaExtractor_getTrackCount(extractor);
  int trackIndex = -1;
  AMediaFormat* trackFormat = nullptr;
  for (int i = 0; i < trackCount; ++i) {
    AMediaFormat* fmt = AMediaExtractor_getTrackFormat(extractor, i);
    if (fmt == nullptr) continue;
    const char* mime = nullptr;
    AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime);
    if (mime != nullptr && std::strncmp(mime, "audio/", 6) == 0) {
      trackIndex = i;
      trackFormat = fmt;
      break;
    }
    deleteMediaFormat(fmt);
  }
  if (trackIndex < 0 || trackFormat == nullptr) {
    LOGE("no audio track found");
    if (trackFormat != nullptr) deleteMediaFormat(trackFormat);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  const char* mimePtr = nullptr;
  AMediaFormat_getString(trackFormat, AMEDIAFORMAT_KEY_MIME, &mimePtr);
  const std::string mime = mimePtr != nullptr ? mimePtr : "";
  int32_t rate = 0, ch = 0;
  AMediaFormat_getInt32(trackFormat, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
  AMediaFormat_getInt32(trackFormat, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
  int64_t durationUs = 0;
  if (!AMediaFormat_getInt64(trackFormat, AMEDIAFORMAT_KEY_DURATION, &durationUs))
    durationUs = 0;
  int32_t bitrate = 0;
  if (!AMediaFormat_getInt32(trackFormat, AMEDIAFORMAT_KEY_BIT_RATE, &bitrate))
    bitrate = 0;
  if (bitrate <= 0) {
    uint8_t head[4096] = {};
    const ssize_t n = ::pread(fd, head, sizeof(head), 0);
    if (n > 0) bitrate = estimateMp3Bitrate(head, (std::size_t)n);
  }
  if (rate <= 0 || ch < 1) {
    LOGE("bad track header: mime=%s rate=%d ch=%d", mime.c_str(), rate, ch);
    deleteMediaFormat(trackFormat);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  if (AMediaExtractor_selectTrack(extractor, trackIndex) != AMEDIA_OK) {
    LOGE("selectTrack failed");
    deleteMediaFormat(trackFormat);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  AMediaCodec* codec =
      AMediaCodec_createDecoderByType(mime.c_str());
  if (codec == nullptr) {
    LOGE("createDecoderByType failed for %s", mime.c_str());
    deleteMediaFormat(trackFormat);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  if (AMediaCodec_configure(codec, trackFormat, nullptr, nullptr, 0) !=
          AMEDIA_OK ||
      AMediaCodec_start(codec) != AMEDIA_OK) {
    LOGE("codec configure/start failed");
    stopAndDeleteCodec(codec);
    deleteMediaFormat(trackFormat);
    AMediaExtractor_delete(extractor);
    ::close(fd);
    return false;
  }
  // --- publish state (the shared loadFile tail drives the rest) ---
  extractor_ = extractor;
  codec_ = codec;
  rawFd_ = fd;
  trackIndex_ = trackIndex;
  codecMime_ = mime;
  channels_ = ch;
  fileSampleRate_ = rate;
  fileDurationFrames_ = durationUsToFrames(durationUs, rate);
  layout_ = detectLayout(channels_);
  lossyFactor_ = lossyFactorFor(mime, bitrate);
  LOGI("mediacodec: mime=%s rate=%d ch=%d bitrate=%d durUs=%lld lossy=%.2f",
       mime.c_str(), rate, ch, bitrate, (long long)durationUs,
       (double)lossyFactor_);
  deleteMediaFormat(trackFormat);
  return true;
}

void SpatialEngine::closeDecoder() {
  stopAndDeleteCodec(asCodec(codec_));
  codec_ = nullptr;
  if (extractor_ != nullptr) {
    AMediaExtractor_delete(asExtractor(extractor_));
    extractor_ = nullptr;
  }
  if (rawFd_ >= 0) {
    ::close(rawFd_);
    rawFd_ = -1;
  }
  trackIndex_ = -1;
  codecMime_.clear();
  lossyFactor_ = 1.0f;
}

void SpatialEngine::decodeLoopCodec() {
  auto* codec = asCodec(codec_);
  auto* extractor = asExtractor(extractor_);
  const int ch = std::max(1, channels_);
  const int inRate = std::max(1, fileSampleRate_);
  const int outRate = std::max(1, streamRate_);
  const double ratio = static_cast<double>(outRate) / inRate;
  const int outCapFrames =
      static_cast<int>(std::ceil(kDecodeChunkFrames *
                                 std::max(ratio, 1.0))) +
      4096;
  std::vector<float> resampled(static_cast<std::size_t>(outCapFrames) * ch);
  std::vector<float> pcmBuf;
  bool inputEos = false;
  bool outputEos = false;

  // Output sample format: 0 = unknown, 2 = PCM16, 4 = float.
  // The output format's pcm-encoding (AudioFormat values: 2 = PCM
  // 16-bit, 4 = float) is authoritative when present; otherwise the
  // first non-silent buffer is classified by magnitude (float audio
  // lies in [-2, 2] and is finite; s16 bytes reinterpreted as float
  // essentially never do). Silence is identical either way and
  // never locks the decision.
  int pcmBytes = 0;
  auto refreshPcmEncoding = [&]() {
    if (codec == nullptr) return;
    AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec);
    if (fmt != nullptr) {
      int32_t enc = 0;
      if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_PCM_ENCODING, &enc)) {
        if (enc == 4) pcmBytes = 4;
        if (enc == 2) pcmBytes = 2;
      }
      AMediaFormat_delete(fmt);
    }
  };
  auto classifyPcm = [&](const uint8_t* base, std::size_t bytes) {
    if (pcmBytes != 0) return pcmBytes;
    const std::size_t n = bytes / sizeof(float);
    const float* f = reinterpret_cast<const float*>(base);
    bool anyNonzero = false;
    bool looksFloat = true;
    const std::size_t check = std::min<std::size_t>(n, 64);
    for (std::size_t i = 0; i < check; ++i) {
      const float v = f[i];
      if (v != 0.0f) anyNonzero = true;
      if (!std::isfinite(v) || v > 2.0f || v < -2.0f) {
        looksFloat = false;
        break;
      }
    }
    if (!anyNonzero) return 4;
    pcmBytes = looksFloat ? 4 : 2;
    return pcmBytes;
  };
  refreshPcmEncoding();

  auto writeFully = [&](const float* src, int frames) {
    int written = 0;
    while (written < frames &&
           !stopDecode_.load(std::memory_order_relaxed)) {
      if (pendingSeek_.load(std::memory_order_relaxed) >= 0) break;
      const std::size_t w =
          ring_.write(src + static_cast<std::size_t>(written) * ch,
                      static_cast<std::size_t>(frames - written));
      written += static_cast<int>(w);
      if (w == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };

  auto flushResamplerTail = [&]() {
    int produced = 0;
    while ((produced = resampler_.flush(resampled.data(), outCapFrames)) > 0) {
      writeFully(resampled.data(), produced);
      if (stopDecode_.load(std::memory_order_relaxed)) break;
    }
  };

  // Recreate (not flush) the decoder on seek: a flush before the
  // first output/format-change can lose codec-specific data, while
  // a fresh configure from the extractor track format is always
  // well-defined. Runs entirely on this decode thread.
  auto handleSeek = [&]() {
    const std::int64_t fileFrame =
        pendingSeek_.exchange(-1, std::memory_order_acq_rel);
    ring_.drainAll();
    resampler_.reset();
    stopAndDeleteCodec(codec);
    codec = nullptr;
    codec_ = nullptr;
    AMediaExtractor_seekTo(extractor,
                           fileFrame * 1000000 / std::max(inRate, 1),
                           AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
    AMediaFormat* fmt =
        AMediaExtractor_getTrackFormat(extractor, trackIndex_);
    AMediaCodec* fresh = (fmt != nullptr && !codecMime_.empty())
                             ? AMediaCodec_createDecoderByType(
                                   codecMime_.c_str())
                             : nullptr;
    if (fresh != nullptr && fmt != nullptr &&
        AMediaCodec_configure(fresh, fmt, nullptr, nullptr, 0) ==
            AMEDIA_OK &&
        AMediaCodec_start(fresh) == AMEDIA_OK) {
      codec = fresh;
      codec_ = fresh;
    } else {
      LOGE("codec recreate after seek failed");
      stopAndDeleteCodec(fresh);
    }
    deleteMediaFormat(fmt);
    inputEos = false;
    outputEos = false;
    pcmBytes = 0;
    if (codec != nullptr) refreshPcmEncoding();
    decodeEof_.store(false, std::memory_order_relaxed);
    finished_.store(false, std::memory_order_relaxed);
  };

  while (!stopDecode_.load(std::memory_order_relaxed)) {
    if (pendingSeek_.load(std::memory_order_relaxed) >= 0) {
      handleSeek();
      if (codec == nullptr) {
        decodeEof_.store(true, std::memory_order_relaxed);
        break;
      }
    }
    if (outputEos) {
      // Park at end-of-stream until a seek (or stop) revives us,
      // mirroring the FLAC path's transport behaviour.
      while (!stopDecode_.load(std::memory_order_relaxed) &&
             pendingSeek_.load(std::memory_order_relaxed) < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      continue;
    }

    // Feed one compressed sample.
    if (!inputEos) {
      const ssize_t inputIdx = AMediaCodec_dequeueInputBuffer(codec, 5000);
      if (inputIdx >= 0) {
        std::size_t size = 0;
        auto* buf = AMediaCodec_getInputBuffer(codec,
                                               (std::size_t)inputIdx, &size);
        if (buf != nullptr) {
          const ssize_t n =
              AMediaExtractor_readSampleData(extractor, buf, size);
          const std::int64_t ptsUs = AMediaExtractor_getSampleTime(extractor);
          const uint64_t timeUs =
              ptsUs > 0 ? (uint64_t)ptsUs : (uint64_t)0;
          if (n < 0) {
            AMediaCodec_queueInputBuffer(codec, (std::size_t)inputIdx, 0, 0,
                                         timeUs,
                                         AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
            inputEos = true;
          } else {
            AMediaCodec_queueInputBuffer(codec, (std::size_t)inputIdx,
                                         (std::size_t)n, 0, timeUs, 0);
            AMediaExtractor_advance(extractor);
          }
        } else {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    }

    // Drain whatever decoded PCM is ready.
    AMediaCodecBufferInfo info{};
    const ssize_t outputIdx =
        AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
    if (outputIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      refreshPcmEncoding();
      continue;
    }
    if (outputIdx >= 0) {
      const bool eos =
          (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
      const bool cfg =
          (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0;
      if (!cfg && info.size > 0) {
        std::size_t outSize = 0;
        uint8_t* buf = AMediaCodec_getOutputBuffer(
            codec, (std::size_t)outputIdx, &outSize);
        if (buf != nullptr && (std::size_t)info.offset <= outSize &&
            (std::size_t)info.size <= outSize - (std::size_t)info.offset) {
          const uint8_t* base = buf + info.offset;
          const int bps = classifyPcm(base, (std::size_t)info.size);
          const std::size_t frames = (std::size_t)info.size /
                                     ((std::size_t)bps * (std::size_t)ch);
          if (frames > 0) {
            if (bps == 4) {
              const float* pcm = reinterpret_cast<const float*>(base);
              pcmBuf.assign(pcm, pcm + frames * (std::size_t)ch);
            } else {
              const int16_t* s16 =
                  reinterpret_cast<const int16_t*>(base);
              pcmBuf.resize(frames * (std::size_t)ch);
              for (std::size_t i = 0; i < frames * (std::size_t)ch; ++i) {
                pcmBuf[i] = s16[i] * (1.0f / 32768.0f);
              }
            }
            const int produced = resampler_.process(
                pcmBuf.data(), (int)frames, resampled.data(), outCapFrames);
            if (produced > 0) writeFully(resampled.data(), produced);
          }
        }
      }
      AMediaCodec_releaseOutputBuffer(codec, (std::size_t)outputIdx, false);
      if (eos) {
        outputEos = true;
        flushResamplerTail();
        decodeEof_.store(true, std::memory_order_relaxed);
      }
    }
  }
}

void SpatialEngine::decodeLoop() {
  if (codec_ != nullptr) {
    decodeLoopCodec();
  } else {
    decodeLoopFlac();
  }
}
// ---------------------------------------------------------------------------
// Audio callback (consumer): variable frames -> fixed 512-frame blocks
// ---------------------------------------------------------------------------

bool SpatialEngine::processNextBlock() {
  if (resetRequested_.exchange(false, std::memory_order_acq_rel)) {
    bank_.reset();
    conditioner_.reset();
    limiter_.reset();
    steeredUpmix_.reset();
    ambience_.reset();
    stagingPos_ = HrtfBank::kBlockSize;
    eofFlushBlocks_ = 0;
    positionFrames_.store(seekBaseFrame_.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  }

  const int inChannels = std::max(1, channels_);
  const std::size_t got =
      ring_.read(inputInterleaved_.data(), HrtfBank::kBlockSize);
  if (got < static_cast<std::size_t>(HrtfBank::kBlockSize)) {
    const bool atEof = decodeEof_.load(std::memory_order_relaxed);
    if (atEof) {
      if (eofFlushBlocks_ >= kEofFlushBlocks && got == 0) {
        return false;  // tails have rung out; callback stops the stream
      }
      ++eofFlushBlocks_;
    }
    // Silence-pad short reads (start-up starvation or EOF tail).
    const std::size_t totalSamples =
        static_cast<std::size_t>(HrtfBank::kBlockSize) *
        static_cast<std::size_t>(inChannels);
    for (std::size_t i = got * static_cast<std::size_t>(inChannels);
         i < totalSamples; ++i) {
      inputInterleaved_[i] = 0.0f;
    }
  } else {
    eofFlushBlocks_ = 0;
  }

  if (layout_ == InputLayout::Stereo && steeredUpmix_.prepared()) {
    steeredUpmix_.process(inputInterleaved_.data(), HrtfBank::kBlockSize,
                          speakerPtrs_);
  } else {
    upmixBlock(layout_, inputInterleaved_.data(), inChannels,
               HrtfBank::kBlockSize, speakerPtrs_);
  }
  conditioner_.process(speakerPtrs_, layout_, HrtfBank::kBlockSize);
  ambience_.process(speakerPtrs_, HrtfBank::kBlockSize);
  bank_.processBlock(hrtfInputs_, speakerPtrs_[kSpeakerLFE],
                     stagingLeft_.data(), stagingRight_.data());
  positionFrames_.fetch_add(HrtfBank::kBlockSize,
                            std::memory_order_relaxed);
  return true;
}

oboe::DataCallbackResult SpatialEngine::onAudioReady(
    oboe::AudioStream* stream, void* audioData, int32_t numFrames) {
  (void)stream;
  auto* out = static_cast<float*>(audioData);
  const float gain = kMasterGain;
  int32_t done = 0;

  while (done < numFrames) {
    if (stagingPos_ >= HrtfBank::kBlockSize) {
      if (!processNextBlock()) {
        for (int32_t i = done * 2; i < numFrames * 2; ++i) {
          out[i] = 0.0f;
        }
        finished_.store(true, std::memory_order_relaxed);
        playing_.store(false, std::memory_order_relaxed);
        return oboe::DataCallbackResult::Stop;
      }
      stagingPos_ = 0;
    }
    const int32_t can = std::min<int32_t>(
        HrtfBank::kBlockSize - stagingPos_, numFrames - done);
    for (int32_t i = 0; i < can; ++i) {
      float l = stagingLeft_[static_cast<std::size_t>(stagingPos_ + i)] * gain;
      float r =
          stagingRight_[static_cast<std::size_t>(stagingPos_ + i)] * gain;
      limiter_.process(l, r);
      out[(done + i) * 2] = l;
      out[(done + i) * 2 + 1] = r;
    }
    stagingPos_ += can;
    done += can;
  }
  return oboe::DataCallbackResult::Continue;
}

}  // namespace spatial

// ---------------------------------------------------------------------------
// JNI bridge (see NativeBridge.kt)
// ---------------------------------------------------------------------------

namespace {

spatial::SpatialEngine* gEngine = nullptr;

spatial::SpatialEngine* engine() { return gEngine; }

}  // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeInit(JNIEnv* env, jobject thiz,
                                                    jobject assetManager) {
  (void)thiz;
  if (gEngine != nullptr) return JNI_TRUE;
  AAssetManager* manager = AAssetManager_fromJava(env, assetManager);
  if (manager == nullptr) return JNI_FALSE;
  gEngine = new spatial::SpatialEngine();
  return gEngine->init(manager) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeLoadFile(JNIEnv* env,
                                                        jobject thiz,
                                                        jint fd) {
  (void)env;
  (void)thiz;
  if (engine() == nullptr) {
    ::close(static_cast<int>(fd));  // ownership contract: always consumed
    return JNI_FALSE;
  }
  return engine()->loadFile(static_cast<int>(fd)) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativePlay(JNIEnv* env, jobject thiz) {
  (void)env;
  (void)thiz;
  if (engine() != nullptr) engine()->play();
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativePause(JNIEnv* env, jobject thiz) {
  (void)env;
  (void)thiz;
  if (engine() != nullptr) engine()->pause();
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeStop(JNIEnv* env, jobject thiz) {
  (void)env;
  (void)thiz;
  if (engine() != nullptr) engine()->stop();
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeSeekToFrame(JNIEnv* env,
                                                           jobject thiz,
                                                           jlong frame) {
  (void)env;
  (void)thiz;
  if (engine() != nullptr) engine()->seekToFrame(static_cast<int64_t>(frame));
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetPositionFrames(JNIEnv* env,
                                                                 jobject thiz) {
  (void)env;
  (void)thiz;
  return engine() != nullptr ? static_cast<jlong>(engine()->positionFrames())
                             : 0;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetDurationFrames(JNIEnv* env,
                                                                 jobject thiz) {
  (void)env;
  (void)thiz;
  return engine() != nullptr ? static_cast<jlong>(engine()->durationFrames())
                             : 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetChannels(JNIEnv* env,
                                                           jobject thiz) {
  (void)env;
  (void)thiz;
  return engine() != nullptr ? static_cast<jint>(engine()->channels()) : 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetSampleRate(JNIEnv* env,
                                                             jobject thiz) {
  (void)env;
  (void)thiz;
  return engine() != nullptr ? static_cast<jint>(engine()->sampleRate()) : 0;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetLayoutName(JNIEnv* env,
                                                             jobject thiz) {
  (void)thiz;
  const char* name =
      engine() != nullptr ? engine()->layoutName() : "No file";
  return env->NewStringUTF(name);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeIsPlaying(JNIEnv* env,
                                                         jobject thiz) {
  (void)env;
  (void)thiz;
  return (engine() != nullptr && engine()->isPlaying()) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeIsFinished(JNIEnv* env,
                                                          jobject thiz) {
  (void)env;
  (void)thiz;
  return (engine() != nullptr && engine()->isFinished()) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetXRunCount(JNIEnv* env,
                                                            jobject thiz) {
  (void)env;
  (void)thiz;
  return engine() != nullptr ? static_cast<jint>(engine()->xRunCount()) : 0;
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeSetSurroundEnabled(
    JNIEnv* env, jobject thiz, jboolean enabled) {
  (void)env;
  (void)thiz;
  if (engine() != nullptr) {
    engine()->setSurroundEnabled(enabled == JNI_TRUE);
  }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeGetSurroundEnabled(
    JNIEnv* env, jobject thiz) {
  (void)env;
  (void)thiz;
  return (engine() != nullptr && engine()->surroundEnabled()) ? JNI_TRUE
                                                             : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_spatialvirtualizer_NativeBridge_nativeRelease(JNIEnv* env,
                                                       jobject thiz) {
  (void)env;
  (void)thiz;
  delete gEngine;
  gEngine = nullptr;
}
