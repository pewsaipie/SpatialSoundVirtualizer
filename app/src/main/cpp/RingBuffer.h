#pragma once

// Lock-free single-producer / single-consumer ring buffer for interleaved
// float PCM. The FLAC decode thread is the producer; the Oboe audio
// callback is the consumer. Monotonic head/tail counters (masked on
// access) mean the buffer can use its full capacity — no wasted slot.
//
// Threading contract:
//   init()        control thread only, no concurrent access (engine
//                 guarantees this by stopping threads first).
//   write()       producer thread only.
//   read()        consumer (audio) thread only — bounded, no allocation.
//   drainAll()    producer thread (seek path); a consumer read racing a
//                 drain may emit at most one stale block while seeking,
//                 which the engine accepts as a brief seek glitch.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace spatial {

class SpscRingBuffer {
 public:
  SpscRingBuffer() = default;
  SpscRingBuffer(const SpscRingBuffer&) = delete;
  SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;

  // capacityFrames must be a power of two.
  bool init(std::size_t capacityFrames, int channels) {
    if (capacityFrames == 0 || (capacityFrames & (capacityFrames - 1)) != 0 ||
        channels < 1) {
      return false;
    }
    capacity_ = capacityFrames;
    mask_ = capacityFrames - 1;
    channels_ = static_cast<std::size_t>(channels);
    buffer_.assign(capacity_ * channels_, 0.0f);
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    return true;
  }

  std::size_t capacityFrames() const { return capacity_; }
  int channels() const { return static_cast<int>(channels_); }

  std::size_t framesAvailable() const {
    const std::size_t head = head_.load(std::memory_order_relaxed);
    const std::size_t tail = tail_.load(std::memory_order_acquire);
    return tail - head;
  }

  std::size_t framesFree() const { return capacity_ - framesAvailable(); }

  // Producer side. Returns frames actually written (<= frames).
  std::size_t write(const float* src, std::size_t frames) {
    if (buffer_.empty() || src == nullptr) return 0;
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    const std::size_t head = head_.load(std::memory_order_acquire);
    const std::size_t freeFrames = capacity_ - (tail - head);
    const std::size_t n = frames < freeFrames ? frames : freeFrames;
    if (n == 0) return 0;
    const std::size_t totalSamples = n * channels_;
    const std::size_t offset = (tail & mask_) * channels_;
    const std::size_t capacitySamples = capacity_ * channels_;
    const std::size_t first = capacitySamples - offset < totalSamples
                                  ? capacitySamples - offset
                                  : totalSamples;
    std::memcpy(buffer_.data() + offset, src, first * sizeof(float));
    if (first < totalSamples) {
      std::memcpy(buffer_.data(), src + first,
                  (totalSamples - first) * sizeof(float));
    }
    tail_.store(tail + n, std::memory_order_release);
    return n;
  }

  // Consumer side (audio thread). Returns frames actually read (<= frames).
  std::size_t read(float* dst, std::size_t frames) {
    if (buffer_.empty() || dst == nullptr) return 0;
    const std::size_t head = head_.load(std::memory_order_relaxed);
    const std::size_t tail = tail_.load(std::memory_order_acquire);
    const std::size_t available = tail - head;
    const std::size_t n = frames < available ? frames : available;
    if (n == 0) return 0;
    const std::size_t totalSamples = n * channels_;
    const std::size_t offset = (head & mask_) * channels_;
    const std::size_t capacitySamples = capacity_ * channels_;
    const std::size_t first = capacitySamples - offset < totalSamples
                                  ? capacitySamples - offset
                                  : totalSamples;
    std::memcpy(dst, buffer_.data() + offset, first * sizeof(float));
    if (first < totalSamples) {
      std::memcpy(dst + first, buffer_.data(),
                  (totalSamples - first) * sizeof(float));
    }
    head_.store(head + n, std::memory_order_release);
    return n;
  }

  // Producer-side seek drain: drop everything currently queued.
  void drainAll() {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    head_.store(tail, std::memory_order_release);
  }

 private:
  std::vector<float> buffer_;
  std::size_t capacity_ = 0;
  std::size_t mask_ = 0;
  std::size_t channels_ = 0;
  // Head and tail on separate cache lines: producer and consumer update
  // different counters in different threads.
  alignas(64) std::atomic<std::size_t> head_{0};
  alignas(64) std::atomic<std::size_t> tail_{0};
};

}  // namespace spatial
