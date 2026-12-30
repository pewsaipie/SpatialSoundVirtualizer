// Host tests for the Android engine's platform-free DSP core
// (HrtfBank, SpeakerLayout upmix, SPSC ring buffer, Resampler).
// These mirror the engine chain: FLAC-rate frames -> resample ->
// upmix -> HrtfBank convolution -> trimmed stereo out.
#include "HrtfBank.h"
#include "Resampler.h"
#include "PeakLimiter.h"
#include "RingBuffer.h"
#include "GeneratedRoomAmbience.h"
#include "SteeredUpmixer.h"
#include "LossyProfile.h"
#include "SurroundConditioner.h"
#include "SpeakerLayout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

using namespace spatial;

static int failures = 0;
#define CHECK(cond, msg)                                       \
  do {                                                         \
    if (!(cond)) {                                             \
      printf("FAIL: %s (line %d)\n", msg, __LINE__);           \
      ++failures;                                              \
    }                                                          \
  } while (0)

// ---------------------------------------------------------------------------
// 1. Streaming convolution vs naive time-domain reference
// ---------------------------------------------------------------------------
static void testConvolution() {
  HrtfBank bank;
  CHECK(bank.prepare(48000), "convolution prepare");
  std::mt19937 rng(42);
  std::uniform_real_distribution<float> dist(-1.f, 1.f);
  std::vector<float> irL(256), irR(256);
  for (auto& v : irL) v = dist(rng) * 0.3f;
  for (auto& v : irR) v = dist(rng) * 0.3f;
  bank.setSpeakerIr(0, irL.data(), irR.data(), 256, 48000);  // FL
  for (int s = 1; s < HrtfBank::kSpeakers; ++s) bank.setSpeakerIdentity(s);

  std::vector<float> in(4 * 512);
  for (auto& v : in) v = dist(rng);
  std::vector<float> refL(in.size() + 256, 0.f), refR(in.size() + 256, 0.f);
  for (size_t n = 0; n < in.size(); ++n)
    for (int k = 0; k < 256; ++k) {
      refL[n + k] += in[n] * irL[k];
      refR[n + k] += in[n] * irR[k];
    }

  std::vector<float> outL, outR, lfe(512, 0.f);
  const float* inputs[HrtfBank::kSpeakers] = {};
  float silence[512] = {};
  for (int s = 0; s < HrtfBank::kSpeakers; ++s) inputs[s] = silence;
  for (int b = 0; b < 4; ++b) {
    inputs[0] = in.data() + b * 512;
    float oL[512], oR[512];
    bank.processBlock(inputs, lfe.data(), oL, oR);
    outL.insert(outL.end(), oL, oL + 512);
    outR.insert(outR.end(), oR, oR + 512);
  }
  double maxErr = 0;
  for (size_t i = 0; i < outL.size(); ++i) {
    maxErr = std::max(maxErr, (double)std::abs(outL[i] - refL[i]));
    maxErr = std::max(maxErr, (double)std::abs(outR[i] - refR[i]));
  }
  printf("convolution max abs err vs naive: %.3e\n", maxErr);
  CHECK(maxErr < 1e-4, "streaming convolution matches naive reference");
}

// ---------------------------------------------------------------------------
// 2. IR resampling + LFE bypass
// ---------------------------------------------------------------------------
static void testIrResampleAndLfe() {
  {
    HrtfBank bank;
    CHECK(bank.prepare(48000), "prepare resample");
    std::vector<float> ir(512, 0.f);
    ir[441] = 0.5f;  // 10 ms at 44.1 kHz -> sample 480 at 48 kHz
    bank.setSpeakerIr(2, ir.data(), ir.data(), 512, 44100);  // C
    for (int s = 0; s < HrtfBank::kSpeakers; ++s)
      if (s != 2) bank.setSpeakerIdentity(s);
    float in[512] = {};
    in[0] = 1.f;
    const float* inputs[HrtfBank::kSpeakers] = {};
    float silence[512] = {};
    for (int s = 0; s < HrtfBank::kSpeakers; ++s) inputs[s] = silence;
    inputs[2] = in;
    float oL[512], oR[512];
    bank.processBlock(inputs, nullptr, oL, oR);
    float peak = 0;
    int peakIdx = -1;
    for (int i = 0; i < 512; ++i)
      if (std::abs(oL[i]) > peak) { peak = std::abs(oL[i]); peakIdx = i; }
    printf("resampled IR peak %.3f at %d (expect near 480)\n", peak, peakIdx);
    CHECK(peakIdx > 460 && peakIdx < 500, "resampled tap near expected position");
  }
  {
    HrtfBank bank;
    CHECK(bank.prepare(48000), "prepare lfe");
    for (int s = 0; s < HrtfBank::kSpeakers; ++s) bank.setSpeakerIdentity(s);
    const float* inputs[HrtfBank::kSpeakers] = {};
    float silence[512] = {};
    for (int s = 0; s < HrtfBank::kSpeakers; ++s) inputs[s] = silence;
    float lfe[512];
    for (int i = 0; i < 512; ++i) lfe[i] = 0.25f;
    float oL[512], oR[512];
    bank.processBlock(inputs, lfe, oL, oR);
    bool ok = true;
    for (int i = 0; i < 512; ++i) ok &= (oL[i] == 0.25f && oR[i] == 0.25f);
    CHECK(ok, "LFE lands unfiltered in both ears");
  }
}

// ---------------------------------------------------------------------------
// 3. Upmix matrices
// ---------------------------------------------------------------------------
static void testUpmix() {
  float bufs[kSpeakerCount][512];
  float* ptrs[kSpeakerCount];
  for (int i = 0; i < kSpeakerCount; ++i) ptrs[i] = bufs[i];

  float in[512 * 2];
  for (int i = 0; i < 512; ++i) { in[i * 2] = 1.f; in[i * 2 + 1] = -1.f; }
  upmixBlock(InputLayout::Stereo, in, 2, 512, ptrs);
  CHECK(std::abs(bufs[kSpeakerC][0]) < 1e-6, "stereo C silent for pure side");
  CHECK(std::abs(bufs[kSpeakerSL][0] - 0.62f) < 1e-6, "stereo SL ambient");
  CHECK(std::abs(bufs[kSpeakerSR][0] + 0.62f) < 1e-6, "stereo SR ambient");
  CHECK(bufs[kSpeakerTFL][0] > bufs[kSpeakerTFR][0], "height follows side");
  CHECK(bufs[kSpeakerLFE][0] == 0.0f,
        "stereo LFE silent (bass stays in fronts)");

  for (int i = 0; i < 512; ++i) { in[i * 2] = 1.f; in[i * 2 + 1] = 1.f; }
  upmixBlock(InputLayout::Stereo, in, 2, 512, ptrs);
  CHECK(std::abs(bufs[kSpeakerC][0] - 0.70f) < 1e-6, "stereo C anchor (v9)");
  CHECK(std::abs(bufs[kSpeakerSL][0]) < 1e-6, "stereo SL silent for pure mid");

  float in6[512 * 6];
  for (int i = 0; i < 512; ++i)
    for (int c = 0; c < 6; ++c) in6[i * 6 + c] = c + 1.f;
  upmixBlock(InputLayout::Surround51, in6, 6, 512, ptrs);
  CHECK(bufs[kSpeakerFL][0] == 1.f && bufs[kSpeakerC][0] == 3.f &&
            bufs[kSpeakerLFE][0] == 4.f && bufs[kSpeakerSR][0] == 6.f,
        "5.1 discrete map");
  CHECK(std::abs(bufs[kSpeakerRL][0] - 5.f * 0.34f) < 1e-6, "5.1 derived rear");

  float in8[512 * 8];
  for (int i = 0; i < 512; ++i)
    for (int c = 0; c < 8; ++c) in8[i * 8 + c] = c + 1.f;
  upmixBlock(InputLayout::Surround71, in8, 8, 512, ptrs);
  CHECK(bufs[kSpeakerRL][0] == 7.f && bufs[kSpeakerRR][0] == 8.f, "7.1 discrete map");

  CHECK(detectLayout(2) == InputLayout::Stereo &&
            detectLayout(6) == InputLayout::Surround51 &&
            detectLayout(8) == InputLayout::Surround71 &&
            detectLayout(1) == InputLayout::Mono,
        "layout detection");
}

// ---------------------------------------------------------------------------
// 4. Ring buffer integrity across wraps (threaded)
// ---------------------------------------------------------------------------
static void testRingBuffer() {
  SpscRingBuffer rb;
  CHECK(rb.init(65536, 2), "ring init");
  const int total = 4 * 65536;
  std::thread producer([&] {
    std::vector<float> chunk(2 * 1024);
    int sent = 0;
    while (sent < total) {
      int n = std::min(1024, total - sent);
      for (int i = 0; i < n; ++i) {
        chunk[i * 2] = (float)(sent + i);
        chunk[i * 2 + 1] = -(float)(sent + i);
      }
      size_t w = rb.write(chunk.data(), n);
      sent += (int)w;
      if (w == 0) std::this_thread::yield();
    }
  });
  bool ok = true;
  int received = 0;
  std::vector<float> tmp(2 * 777);
  while (received < total && ok) {
    size_t r = rb.read(tmp.data(), 777);
    for (size_t i = 0; i < r; ++i) {
      float expect = (float)(received + (int)i);
      if (tmp[i * 2] != expect || tmp[i * 2 + 1] != -expect) { ok = false; break; }
    }
    received += (int)r;
    if (r == 0) std::this_thread::yield();
  }
  producer.join();
  CHECK(ok, "ring buffer preserves order/content across wraps");
  CHECK(received == total, "ring buffer delivered all frames");
}

// ---------------------------------------------------------------------------
// 5. Resampler: frame counts, pitch, level, DC, reset
// ---------------------------------------------------------------------------
static std::vector<float> resampleAll(Resampler& rs, const std::vector<float>& in, int ch) {
  std::vector<float> out;
  out.reserve(in.size() * 2);
  std::vector<float> buf(65536);
  const int chunk = 2048;
  for (size_t off = 0; off < in.size(); off += (size_t)chunk * ch) {
    int frames = (int)std::min((size_t)chunk, (in.size() - off) / ch);
    int n = rs.process(in.data() + off, frames, buf.data(), 65536);
    out.insert(out.end(), buf.data(), buf.data() + (size_t)n * ch);
  }
  int n;
  while ((n = rs.flush(buf.data(), 65536)) > 0)
    out.insert(out.end(), buf.data(), buf.data() + (size_t)n * ch);
  return out;
}

static double zeroCrossFreq(const std::vector<float>& x, int ch, int skip, int frames, int rate) {
  int crossings = 0;
  for (int i = skip + 1; i < skip + frames; ++i) {
    float a = x[(size_t)i * ch], b = x[(size_t)(i - 1) * ch];
    if (a >= 0 && b < 0) ++crossings;
  }
  return (double)crossings * rate / frames;
}

static void testResampler() {
  {
    Resampler rs;
    CHECK(rs.prepare(48000, 48000, 2), "resampler passthrough prepare");
    CHECK(rs.passthrough(), "resampler passthrough flag");
    std::vector<float> in = {0.1f, -0.2f, 0.3f, -0.4f, 0.5f, -0.6f};
    float out[6];
    int n = rs.process(in.data(), 3, out, 3);
    CHECK(n == 3 && out[0] == 0.1f && out[5] == -0.6f, "resampler passthrough identity");
    CHECK(rs.flush(out, 3) == 0, "resampler passthrough flush empty");
  }
  struct Case { int in, out; double freq; };
  const Case cases[] = {{48000, 44100, 1000}, {44100, 48000, 1000}, {48000, 96000, 1000},
                        {96000, 48000, 1000}, {48000, 44100, 10000}, {44100, 48000, 15000}};
  for (const Case& c : cases) {
    int ch = 2, frames = c.in;
    std::vector<float> in((size_t)frames * ch);
    for (int i = 0; i < frames; ++i) {
      float v = 0.8f * sinf(2 * M_PI * (float)c.freq * i / c.in);
      in[(size_t)i * ch] = v;
      in[(size_t)i * ch + 1] = -v;
    }
    Resampler rs;
    CHECK(rs.prepare(c.in, c.out, ch), "resampler prepare case");
    auto outv = resampleAll(rs, in, ch);
    int outFrames = (int)(outv.size() / ch);
    double fEst = zeroCrossFreq(outv, ch, c.out / 4, c.out / 2, c.out);
    double sum2 = 0;
    int cnt = 0;
    for (int i = outFrames / 4; i < outFrames / 2; ++i) {
      double v = outv[(size_t)i * ch];
      sum2 += v * v;
      ++cnt;
    }
    double rms = std::sqrt(sum2 / std::max(1, cnt));
    printf("resample %d->%d @%.0fHz: frames=%d freq=%.1f rms=%.3f\n",
           c.in, c.out, c.freq, outFrames, fEst, rms);
    CHECK(std::abs(outFrames - c.out) <= 4, "resampler frame count");
    CHECK(std::abs(fEst - c.freq) <= 5.0, "resampler preserves pitch (no speed change)");
    CHECK(rms > 0.52 && rms < 0.62, "resampler preserves level");
  }
  {
    Resampler rs;
    CHECK(rs.prepare(48000, 44100, 1), "resampler dc prepare");
    std::vector<float> in(48000, 0.5f);
    auto outv = resampleAll(rs, in, 1);
    CHECK(std::abs(outv[outv.size() / 2] - 0.5f) < 0.01, "resampler DC gain unity");
    rs.reset();
    auto again = resampleAll(rs, in, 1);
    CHECK(again.size() == outv.size(), "resampler reset reproduces length");
  }
}

// ---------------------------------------------------------------------------
// 6. Headroom regression: clean direct-path IRs + default trim must not
//    clip a loud sine (the v1 noise IRs + unity gain clipped ~50% of
//    samples). Synthetic fractional-delay taps stand in for HRIRs.
// ---------------------------------------------------------------------------
static void testHeadroom() {
  struct Delay { int l, r; float gl, gr; };
  const Delay delays[HrtfBank::kSpeakers] = {
      {8, 20, 1.0f, 0.7f},   {20, 8, 0.7f, 1.0f},  {12, 12, 0.85f, 0.85f},
      {6, 32, 1.0f, 0.55f},  {32, 6, 0.55f, 1.0f}, {14, 26, 0.8f, 0.65f},
      {26, 14, 0.65f, 0.8f}, {10, 22, 0.9f, 0.7f}, {22, 10, 0.7f, 0.9f},
      {16, 28, 0.7f, 0.6f},  {28, 16, 0.6f, 0.7f}};
  HrtfBank bank;
  CHECK(bank.prepare(48000), "headroom prepare");
  for (int s = 0; s < HrtfBank::kSpeakers; ++s) {
    float irL[512] = {}, irR[512] = {};
    irL[delays[s].l] = delays[s].gl;
    irL[delays[s].l + 1] = delays[s].gl * 0.4f;
    irR[delays[s].r] = delays[s].gr;
    irR[delays[s].r + 1] = delays[s].gr * 0.4f;
    bank.setSpeakerIr(s, irL, irR, 512, 48000);
  }
  float spk[kSpeakerCount][512];
  float* ptrs[kSpeakerCount];
  for (int s = 0; s < kSpeakerCount; ++s) ptrs[s] = spk[s];
  static const int order[HrtfBank::kSpeakers] = {
      kSpeakerFL, kSpeakerFR, kSpeakerC,  kSpeakerSL,  kSpeakerSR,
      kSpeakerRL, kSpeakerRR,  kSpeakerTFL, kSpeakerTFR, kSpeakerTRL, kSpeakerTRR};
  const float* hIn[HrtfBank::kSpeakers];
  for (int s = 0; s < HrtfBank::kSpeakers; ++s) hIn[s] = ptrs[order[s]];

  const int total = 48000;
  float interleaved[512 * 2];
  double peakTrimmed = 0;
  // Mono 0.5-amplitude sine is the worst case for coherent summation.
  for (int b = 0; b < total / 512; ++b) {
    for (int i = 0; i < 512; ++i) {
      float v = 0.5f * sinf(2 * M_PI * 1000.0f * (b * 512 + i) / 48000.0f);
      interleaved[i * 2] = v;
      interleaved[i * 2 + 1] = v;
    }
    upmixBlock(InputLayout::Stereo, interleaved, 2, 512, ptrs);
    float oL[512], oR[512];
    bank.processBlock(hIn, ptrs[kSpeakerLFE], oL, oR);
    if (b >= 10) {  // settled
      for (int i = 0; i < 512; ++i) {
        peakTrimmed = std::max(peakTrimmed, (double)std::abs(oL[i] * 0.48f));
        peakTrimmed = std::max(peakTrimmed, (double)std::abs(oR[i] * 0.48f));
      }
    }
  }
  printf("headroom: worst-case mono sine peak after 0.48 trim = %.3f\n", peakTrimmed);
  CHECK(peakTrimmed < 1.0, "default trim keeps worst-case sine below clipping");
}

// ---------------------------------------------------------------------------
// 7. Resampler long-stream stability + alias rejection (regressions found
//    via on-device reports: variable pace and HF grain)
// ---------------------------------------------------------------------------
static void testResamplerLongStream() {
  const int ch = 1, frames = 480000;  // 10 s
  std::vector<float> in(frames);
  for (int i = 0; i < frames; ++i)
    in[i] = 0.8f * sinf(2 * M_PI * 440.0f * i / 48000.0f);
  Resampler rs;
  CHECK(rs.prepare(48000, 44100, ch), "long-stream prepare");
  auto out = resampleAll(rs, in, ch);
  printf("long-stream: outFrames=%zu (expect ~441000)\n", out.size());
  CHECK(std::abs((int)out.size() - 441000) <= 2, "long-stream frame count exact");
  double maxDev = 0;
  for (int w = 0; w < 20; ++w) {
    double f = zeroCrossFreq(out, ch, w * 22050, 22050, 44100);
    maxDev = std::max(maxDev, std::abs(f - 440.0));
  }
  printf("long-stream: max window freq deviation = %.2f Hz\n", maxDev);
  CHECK(maxDev <= 4.0, "no wow/flutter over long stream");
}

static void testResamplerAliasRejection() {
  // 23.5 kHz tone is above the 44.1 kHz Nyquist (22.05 kHz): a good
  // resampler rejects it; a short kernel aliases it in audibly
  // (the previous 32-tap kernel measured only -17 dB residual).
  const int ch = 1, frames = 48000;
  std::vector<float> in(frames);
  {
    // Double-phase stimulus: float sinf() argument rounding alone
    // floors the measurement near -57 dB and hides the true floor.
    double ph = 0;
    const double step = 2 * M_PI * 23500.0 / 48000.0;
    for (int i = 0; i < frames; ++i) {
      in[i] = (float)(0.8 * std::sin(ph));
      ph += step;
      if (ph > 4 * M_PI) ph -= 4 * M_PI;
    }
  }
  Resampler rs;
  CHECK(rs.prepare(48000, 44100, ch), "alias prepare");
  auto out = resampleAll(rs, in, ch);
  double sum2 = 0;
  int cnt = 0;
  for (size_t i = out.size() / 4; i < out.size() / 2; ++i) {
    sum2 += (double)out[i] * out[i];
    ++cnt;
  }
  double rms = std::sqrt(sum2 / std::max(1, cnt));
  double db = 20 * log10(rms / 0.566 + 1e-12);
  printf("alias rejection: residual %.1f dB (must be < -80 dB)\n", db);
  CHECK(db < -80.0, "deep alias rejection near output Nyquist");
}

// ---------------------------------------------------------------------------
// 8. Surround conditioner: decorrelation of derived channels, height
//    high-pass, rear low-pass, discrete-bed passthrough
// ---------------------------------------------------------------------------
static void testConditioner() {
  SurroundConditioner cond;
  CHECK(cond.prepare(48000), "conditioner prepare");
  float spk[kSpeakerCount][512];
  float* ptrs[kSpeakerCount];
  for (int s = 0; s < kSpeakerCount; ++s) ptrs[s] = spk[s];

  {
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> unif(-0.8f, 0.8f);
    std::vector<float> slOut, srOut;
    for (int b = 0; b < 100; ++b) {
      for (int i = 0; i < 512; ++i) {
        float v = unif(rng);
        spk[kSpeakerSL][i] = v;
        spk[kSpeakerSR][i] = v;
      }
      cond.process(ptrs, InputLayout::Stereo, 512);
      if (b >= 50) {
        slOut.insert(slOut.end(), spk[kSpeakerSL], spk[kSpeakerSL] + 512);
        srOut.insert(srOut.end(), spk[kSpeakerSR], spk[kSpeakerSR] + 512);
      }
    }
    double peak = 0;
    for (int lag = 0; lag <= 128; ++lag) {
      double num = 0, da = 0, db = 0;
      for (size_t i = 0; i + lag < slOut.size(); ++i) {
        num += slOut[i] * srOut[i + lag];
        da += slOut[i] * slOut[i];
        db += srOut[i + lag] * srOut[i + lag];
      }
      peak = std::max(peak, std::abs(num / std::sqrt(da * db)));
    }
    printf("conditioner decorrelation peak |corr| = %.3f (was 1.0)\n", peak);
    CHECK(peak < 0.45, "derived channels decorrelated");
  }

  auto sineRms = [&](int chIdx, double freq, InputLayout lay) {
    cond.reset();
    double s2 = 0;
    int cnt = 0;
    for (int b = 0; b < 200; ++b) {
      for (int i = 0; i < 512; ++i)
        spk[chIdx][i] = 0.8f * sinf(2 * M_PI * (float)freq * (b * 512 + i) / 48000.0f);
      cond.process(ptrs, lay, 512);
      if (b >= 180) {
        for (int i = 0; i < 512; ++i) {
          double v = spk[chIdx][i];
          s2 += v * v;
          ++cnt;
        }
      }
    }
    return std::sqrt(s2 / cnt);
  };
  double lf = sineRms(kSpeakerTFL, 100.0, InputLayout::Stereo);
  double hf = sineRms(kSpeakerTFL, 3000.0, InputLayout::Stereo);
  printf("conditioner height HP: 100Hz/3kHz RMS ratio = %.3f\n", lf / hf);
  CHECK(lf / hf < 0.35, "height high-pass attenuates LF");
  CHECK(hf > 0.48, "height high-pass preserves presence band");
  double rHf = sineRms(kSpeakerRL, 12000.0, InputLayout::Stereo);
  double rMid = sineRms(kSpeakerRL, 1000.0, InputLayout::Stereo);
  printf("conditioner rear LP: 12kHz/1kHz RMS ratio = %.3f\n", rHf / rMid);
  CHECK(rHf / rMid < 0.65, "rear low-pass attenuates HF");
  CHECK(rMid > 0.48, "rear low-pass preserves mid band");
  double sLf = sineRms(kSpeakerSL, 100.0, InputLayout::Stereo);
  double sHf = sineRms(kSpeakerSL, 3000.0, InputLayout::Stereo);
  printf("conditioner side HP: 100Hz/3kHz RMS ratio = %.3f\n", sLf / sHf);
  CHECK(sLf / sHf < 0.25, "side high-pass keeps bass in the fronts");
  CHECK(sHf > 0.48, "side high-pass preserves presence band");

  {
    cond.reset();
    float ref[512];
    for (int i = 0; i < 512; ++i) {
      ref[i] = 0.001f * i - 0.25f;
      spk[kSpeakerFL][i] = ref[i];
    }
    cond.process(ptrs, InputLayout::Surround71, 512);
    bool same = true;
    for (int i = 0; i < 512; ++i) same &= (spk[kSpeakerFL][i] == ref[i]);
    CHECK(same, "discrete FL untouched in 7.1 layout");
  }

  {
    // Mix = 0 must silence every derived surround/height channel
    // while leaving the fronts bit-untouched. The synthesised
    // stereo centre stays (v9 measured-HRIR fill: without it the
    // FL+FR ear sum dips ~9 dB near 1.3 kHz and OFF sounds hollow).
    cond.reset();
    cond.setMix(0.0f);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> unif(-0.8f, 0.8f);
    float flRef[512];
    float cRef[512];
    for (int i = 0; i < 512; ++i) {
      flRef[i] = unif(rng);
      spk[kSpeakerFL][i] = flRef[i];
      spk[kSpeakerFR][i] = unif(rng);
      spk[kSpeakerC][i] = cRef[i] = unif(rng);
      spk[kSpeakerSL][i] = unif(rng);
      spk[kSpeakerSR][i] = unif(rng);
      spk[kSpeakerRL][i] = unif(rng);
      spk[kSpeakerRR][i] = unif(rng);
      spk[kSpeakerTFL][i] = unif(rng);
      spk[kSpeakerTRR][i] = unif(rng);
    }
    cond.process(ptrs, InputLayout::Stereo, 512);
    bool frontsSame = true, derivedZero = true, centreSame = true;
    for (int i = 0; i < 512; ++i) {
      frontsSame &= (spk[kSpeakerFL][i] == flRef[i]);
      centreSame &= (spk[kSpeakerC][i] == cRef[i]);
      derivedZero &= (spk[kSpeakerSL][i] == 0.0f &&
                      spk[kSpeakerSR][i] == 0.0f && spk[kSpeakerRL][i] == 0.0f &&
                      spk[kSpeakerRR][i] == 0.0f && spk[kSpeakerTFL][i] == 0.0f &&
                      spk[kSpeakerTRR][i] == 0.0f);
    }
    CHECK(frontsSame, "mix=0 leaves fronts untouched");
    CHECK(derivedZero, "mix=0 silences derived channels");
    CHECK(centreSame, "mix=0 keeps synth centre (measured-HRIR fill)");
    cond.setMix(0.5f);
    CHECK(std::abs(cond.mix() - 0.5f) < 1e-6, "mix getter");
    cond.setMix(1.0f);
  }

  {
    auto slRmsAtMix = [&](float m) {
      cond.reset();
      cond.setMix(m);
      std::mt19937 rng(9);
      std::uniform_real_distribution<float> unif(-0.8f, 0.8f);
      double s2 = 0;
      int cnt = 0;
      for (int b = 0; b < 60; ++b) {
        for (int i = 0; i < 512; ++i) spk[kSpeakerSL][i] = unif(rng);
        cond.process(ptrs, InputLayout::Stereo, 512);
        if (b >= 40) {
          for (int i = 0; i < 512; ++i) {
            double v = spk[kSpeakerSL][i];
            s2 += v * v;
            ++cnt;
          }
        }
      }
      cond.setMix(1.0f);
      return std::sqrt(s2 / cnt);
    };
    double r1 = slRmsAtMix(1.0f);
    double r05 = slRmsAtMix(0.5f);
    printf("conditioner mix scaling: mix1=%.3f mix0.5=%.3f\n", r1, r05);
    CHECK(std::abs(r05 - 0.5 * r1) < 0.01, "mix scales derived RMS linearly");
  }
}


// ---------------------------------------------------------------------------
// 9. Look-ahead peak limiter: unity below ceiling, ceiling held above,
//    stereo-linked gain, releases back to unity
// ---------------------------------------------------------------------------
static void testPeakLimiter() {
  PeakLimiter lim;
  CHECK(lim.prepare(48000), "limiter prepare");
  const int D = PeakLimiter::kDelaySamples;

  {
    lim.reset();
    bool ok = true;
    for (int i = 0; i < 4800; ++i) {
      float v = 0.5f * sinf(2 * M_PI * 440.0f * i / 48000.0f);
      float l = v, r = v;
      lim.process(l, r);
      float expect = (i >= D)
          ? 0.5f * sinf(2 * M_PI * 440.0f * (i - D) / 48000.0f) : 0.0f;
      ok &= std::abs(l - expect) < 1e-6 && std::abs(r - expect) < 1e-6;
    }
    CHECK(ok, "limiter unity + delay below ceiling");
  }

  {
    lim.reset();
    double peak = 0;
    for (int i = 0; i < 9600; ++i) {
      float v = i < 4800 ? 1.8f * sinf(2 * M_PI * 1000.0f * i / 48000.0f) : 0.0f;
      float l = v, r = v;
      lim.process(l, r);
      peak = std::max(peak, (double)std::abs(l));
    }
    printf("limiter ceiling: 1.8-amp burst peak out = %.4f (ceiling %.2f)\n",
           peak, (double)PeakLimiter::kCeiling);
    CHECK(peak <= (double)PeakLimiter::kCeiling * 1.02, "limiter holds ceiling");
    CHECK(peak > (double)PeakLimiter::kCeiling * 0.95,
          "limiter passes loud signal at ceiling (not muted)");
  }

  {
    lim.reset();
    float l = 0, r = 0;
    for (int i = 2400; i < 9600; ++i) {  // deep in burst, gain settled
      l = 1.8f * sinf(2 * M_PI * 1000.0f * i / 48000.0f);
      r = 0.25f * l;
      lim.process(l, r);
    }
    CHECK(std::abs(r - 0.25f * l) < 1e-5, "limiter gain is stereo-linked");

    bool recovered = false;
    for (int i = 0; i < 48000; ++i) {
      float v = 0.3f * sinf(2 * M_PI * 440.0f * i / 48000.0f);
      float ll = v, rr = v;
      lim.process(ll, rr);
      if (i == 47999) recovered = lim.gain() > 0.98f;
    }
    CHECK(recovered, "limiter releases to unity after burst");
  }
}


// ---------------------------------------------------------------------------
// 10. Steered upmixer: fronts bit-passthrough, mono stays front, diffuse
//     content opens surrounds, hard pan stays put, reset deterministic
// ---------------------------------------------------------------------------
static void testSteeredUpmix() {
  SteeredUpmixer up;
  CHECK(up.prepare(48000), "steered prepare");
  float bufs[kSpeakerCount][512];
  float* ptrs[kSpeakerCount];
  for (int i = 0; i < kSpeakerCount; ++i) ptrs[i] = bufs[i];
  float in[512 * 2];

  auto runBlocks = [&](int blocks, int mode, std::mt19937& rng) {
    std::uniform_real_distribution<float> unif(-0.7f, 0.7f);
    double eFL = 0, eSL = 0, eSR = 0;
    long n = 0;
    for (int b = 0; b < blocks; ++b) {
      for (int i = 0; i < 512; ++i) {
        float l = 0, r = 0;
        if (mode == 1) {
          l = r = 0.5f * sinf(2 * M_PI * 440.0f * (b * 512 + i) / 48000.0f);
        } else if (mode == 2) {
          l = unif(rng); r = unif(rng);
        } else if (mode == 3) {
          l = unif(rng); r = 0.0f;
        }
        in[i * 2] = l; in[i * 2 + 1] = r;
      }
      up.process(in, 512, ptrs);
      if (b >= blocks / 2) {
        for (int i = 0; i < 512; ++i) {
          eFL += (double)bufs[kSpeakerFL][i] * bufs[kSpeakerFL][i];
          eSL += (double)bufs[kSpeakerSL][i] * bufs[kSpeakerSL][i];
          eSR += (double)bufs[kSpeakerSR][i] * bufs[kSpeakerSR][i];
          ++n;
        }
      }
    }
    return std::vector<double>{std::sqrt(eFL / n), std::sqrt(eSL / n),
                               std::sqrt(eSR / n)};
  };

  {
    up.reset();
    std::mt19937 rng(5);
    auto e = runBlocks(100, 0, rng);
    CHECK(e[0] == 0.0 && e[1] == 0.0, "steered silent in -> silent out");
  }
  {
    // Fronts are a bit-transparent passthrough; LFE silent.
    up.reset();
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> unif(-0.7f, 0.7f);
    bool ok = true;
    for (int b = 0; b < 20; ++b) {
      for (int i = 0; i < 512; ++i) { in[i * 2] = unif(rng); in[i * 2 + 1] = unif(rng); }
      up.process(in, 512, ptrs);
      for (int i = 0; i < 512; ++i) {
        ok &= (bufs[kSpeakerFL][i] == in[i * 2]) &&
              (bufs[kSpeakerFR][i] == in[i * 2 + 1]) &&
              (bufs[kSpeakerLFE][i] == 0.0f);
      }
    }
    CHECK(ok, "steered fronts bit-exact passthrough, LFE silent");
  }
  {
    up.reset();
    std::mt19937 rng(5);
    auto e = runBlocks(200, 1, rng);
    CHECK(e[1] < 1e-6 && e[2] < 1e-6, "steered mono stays in fronts");
    CHECK(e[0] > 0.3, "steered mono front level sane");
  }
  double slDiffuse = 0, slPanned = 0;
  {
    up.reset();
    std::mt19937 rng(6);
    auto e = runBlocks(400, 2, rng);
    slDiffuse = e[1];
    printf("steered diffuse: SL/FL RMS ratio = %.3f\n", e[1] / e[0]);
    CHECK(e[1] / e[0] > 0.35, "steered diffuse opens surrounds");
  }
  {
    up.reset();
    std::mt19937 rng(6);
    auto e = runBlocks(400, 3, rng);
    slPanned = e[1];
    printf("steered hard-pan: SL/FL RMS ratio = %.3f\n", e[1] / e[0]);
    CHECK(e[1] / e[0] < 0.40, "steered hard pan stays in front");
  }
  printf("steered diffuse/panned SL ratio = %.2f\n",
         slDiffuse / (slPanned + 1e-12));
  CHECK(slDiffuse / (slPanned + 1e-12) > 1.8, "diffuseness steers surround level");
  {
    std::mt19937 rng(8);
    std::uniform_real_distribution<float> unif(-0.7f, 0.7f);
    float inCopy[512 * 2];
    for (int i = 0; i < 512; ++i) { inCopy[i * 2] = unif(rng); inCopy[i * 2 + 1] = unif(rng); }
    up.reset(); up.process(inCopy, 512, ptrs);
    float snap[512];
    for (int i = 0; i < 512; ++i) snap[i] = bufs[kSpeakerSL][i];
    up.reset(); up.process(inCopy, 512, ptrs);
    bool same = true;
    for (int i = 0; i < 512; ++i) same &= (bufs[kSpeakerSL][i] == snap[i]);
    CHECK(same, "steered reset is deterministic");
  }
}


// ---------------------------------------------------------------------------
// 11. Generated room ambience: silent in -> silent out, impulse tail
//     decays but rings, mix=0 gates exactly, stable under loud noise
// ---------------------------------------------------------------------------
static void testAmbience() {
  GeneratedRoomAmbience amb;
  CHECK(amb.prepare(48000), "ambience prepare");
  float bufs[kSpeakerCount][512] = {};
  float* ptrs[kSpeakerCount];
  for (int i = 0; i < kSpeakerCount; ++i) ptrs[i] = bufs[i];
  const int tapIdx[6] = {kSpeakerRL, kSpeakerRR, kSpeakerTFL,
                         kSpeakerTFR, kSpeakerTRL, kSpeakerTRR};
  auto zeroTaps = [&]() {
    for (int t = 0; t < 6; ++t)
      for (int i = 0; i < 512; ++i) bufs[tapIdx[t]][i] = 0.0f;
  };

  {
    amb.reset();
    bool zero = true;
    for (int b = 0; b < 10; ++b) {
      zeroTaps();
      amb.process(ptrs, 512);
      for (int t = 0; t < 6; ++t)
        for (int i = 0; i < 512; ++i) zero &= (bufs[tapIdx[t]][i] == 0.0f);
    }
    CHECK(zero, "ambience silent in -> silent out");
  }

  {
    amb.reset();
    amb.setMix(1.0f);
    double blockE[24] = {};
    double peak = 0;
    for (int b = 0; b < 24; ++b) {
      for (int i = 0; i < 512; ++i) {
        float v = (b == 0 && i == 0) ? 1.0f : 0.0f;
        bufs[kSpeakerFL][i] = v;
        bufs[kSpeakerFR][i] = v;
      }
      zeroTaps();
      amb.process(ptrs, 512);
      for (int t = 0; t < 6; ++t)
        for (int i = 0; i < 512; ++i) {
          double v = bufs[tapIdx[t]][i];
          blockE[b] += v * v;
          peak = std::max(peak, std::abs(v));
        }
    }
    printf("ambience tail: E[2]=%.5f E[20]=%.7f peak=%.3f\n",
           blockE[2], blockE[20], peak);
    CHECK(blockE[2] > 0.0, "ambience tail present after impulse");
    CHECK(blockE[20] > 0.0 && blockE[20] < blockE[2] * 0.5,
          "ambience tail decays");
    CHECK(peak < 2.0 && peak > 0.01, "ambience impulse response bounded");
  }

  {
    amb.reset();
    amb.setMix(0.0f);
    std::mt19937 rng(4);
    std::uniform_real_distribution<float> unif(-1.0f, 1.0f);
    for (int i = 0; i < 512; ++i) {
      bufs[kSpeakerFL][i] = unif(rng);
      bufs[kSpeakerFR][i] = unif(rng);
    }
    zeroTaps();
    amb.process(ptrs, 512);
    bool zero = true;
    for (int t = 0; t < 6; ++t)
      for (int i = 0; i < 512; ++i) zero &= (bufs[tapIdx[t]][i] == 0.0f);
    CHECK(zero, "ambience mix=0 gates exactly");
    amb.setMix(1.0f);
  }

  {
    amb.reset();
    std::mt19937 rng(4);
    std::uniform_real_distribution<float> unif(-1.0f, 1.0f);
    double peak = 0;
    bool finite = true;
    for (int b = 0; b < 140; ++b) {
      for (int i = 0; i < 512; ++i) {
        bufs[kSpeakerFL][i] = unif(rng);
        bufs[kSpeakerFR][i] = unif(rng);
      }
      zeroTaps();
      amb.process(ptrs, 512);
      for (int t = 0; t < 6; ++t)
        for (int i = 0; i < 512; ++i) {
          float v = bufs[tapIdx[t]][i];
          finite &= std::isfinite(v);
          peak = std::max(peak, (double)std::abs(v));
        }
    }
    printf("ambience loud-noise peak = %.3f\n", peak);
    CHECK(finite && peak < 5.0, "ambience stable under loud noise");
  }

  {
    std::mt19937 rng(8);
    std::uniform_real_distribution<float> unif(-0.7f, 0.7f);
    for (int i = 0; i < 512; ++i) {
      bufs[kSpeakerFL][i] = unif(rng);
      bufs[kSpeakerFR][i] = unif(rng);
    }
    amb.reset(); zeroTaps(); amb.process(ptrs, 512);
    float snap[512];
    for (int i = 0; i < 512; ++i) snap[i] = bufs[kSpeakerRL][i];
    amb.reset(); zeroTaps(); amb.process(ptrs, 512);
    bool same = true;
    for (int i = 0; i < 512; ++i) same &= (bufs[kSpeakerRL][i] == snap[i]);
    CHECK(same, "ambience reset is deterministic");
  }
}


// ---------------------------------------------------------------------------
// 12. Lossy profile: container sniffing, dose tiers, dose scaling
//     (derived channels scale, fronts never touched)
// ---------------------------------------------------------------------------
static void testLossyProfile() {
  const uint8_t flac[8] = {'f', 'L', 'a', 'C', 0, 0, 0, 0};
  CHECK(sniffContainer(flac, sizeof(flac)) == ContainerKind::Flac,
        "sniff fLaC");
  const uint8_t id3[8] = {'I', 'D', '3', 4, 0, 0, 0, 0};
  CHECK(sniffContainer(id3, sizeof(id3)) == ContainerKind::Mp3,
        "sniff ID3 -> MP3");
  const uint8_t mp3frame[8] = {0xFF, 0xFB, 0x90, 0x00, 0, 0, 0, 0};
  CHECK(sniffContainer(mp3frame, sizeof(mp3frame)) == ContainerKind::Mp3,
        "sniff MP3 frame sync");
  const uint8_t adts[8] = {0xFF, 0xF1, 0x50, 0x80, 0, 0, 0, 0};
  CHECK(sniffContainer(adts, sizeof(adts)) == ContainerKind::AacAdts,
        "sniff ADTS AAC");
  const uint8_t mp4[12] = {0, 0, 0, 0x18, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm'};
  CHECK(sniffContainer(mp4, sizeof(mp4)) == ContainerKind::Mp4,
        "sniff MP4 ftyp");
  const uint8_t ebml[8] = {0x1A, 0x45, 0xDF, 0xA3, 0, 0, 0, 0};
  CHECK(sniffContainer(ebml, sizeof(ebml)) == ContainerKind::Matroska,
        "sniff Matroska/WebM EBML");
  CHECK(sniffContainer(nullptr, 0) == ContainerKind::Unknown,
        "sniff null -> Unknown");
  CHECK(sniffContainer(flac, 2) == ContainerKind::Unknown,
        "sniff short -> Unknown");

  CHECK(lossyFactorFor("audio/flac", 0) == 1.0f, "dose FLAC = 1.0");
  CHECK(lossyFactorFor("audio/x-flac", 900000) == 1.0f,
        "dose x-flac = 1.0");
  CHECK(lossyFactorFor("audio/mpeg", 320000) == 0.85f, "dose 320k = 0.85");
  CHECK(lossyFactorFor("audio/mpeg", 128000) == 0.75f, "dose 128k = 0.75");
  CHECK(lossyFactorFor("audio/mpeg", 64000) == 0.65f, "dose 64k = 0.65");
  CHECK(lossyFactorFor("audio/opus", 0) == 0.80f, "dose opus unknown = 0.80");
  CHECK(lossyFactorFor("audio/mp4a-latm", 256000) == 0.85f,
        "dose AAC 256k = 0.85");

  // Dose scales the steered derives but never the fronts.
  SteeredUpmixer up;
  CHECK(up.prepare(48000), "dose steered prepare");
  float bufs[kSpeakerCount][512];
  float* ptrs[kSpeakerCount];
  for (int i = 0; i < kSpeakerCount; ++i) ptrs[i] = bufs[i];
  float in[512 * 2];
  auto measure = [&](float dose) {
    up.setLossyFactor(dose);
    up.reset();
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> unif(-0.7f, 0.7f);
    double eSL = 0, eFL = 0;
    long n = 0;
    bool frontsExact = true;
    for (int b = 0; b < 100; ++b) {
      for (int i = 0; i < 512; ++i) {
        in[i * 2] = unif(rng);
        in[i * 2 + 1] = unif(rng);
      }
      up.process(in, 512, ptrs);
      for (int i = 0; i < 512; ++i) {
        frontsExact &= (bufs[kSpeakerFL][i] == in[i * 2]) &&
                       (bufs[kSpeakerFR][i] == in[i * 2 + 1]);
      }
      if (b >= 50) {
        for (int i = 0; i < 512; ++i) {
          eSL += (double)bufs[kSpeakerSL][i] * bufs[kSpeakerSL][i];
          eFL += (double)bufs[kSpeakerFL][i] * bufs[kSpeakerFL][i];
          ++n;
        }
      }
    }
    CHECK(frontsExact, "dose never touches fronts");
    return std::sqrt(eSL / (double)n) / std::sqrt(eFL / (double)n);
  };
  const double full = measure(1.0f);
  const double half = measure(0.5f);
  const double ratio = half / full;
  printf("dose check: SL/FL full=%.4f half=%.4f ratio=%.3f\n", full, half,
         ratio);
  CHECK(ratio > 0.42 && ratio < 0.58, "dose 0.5 scales derives ~0.5x");
  CHECK(up.lossyFactor() == 0.5f, "dose persists across reset");
}

int main() {
  testConvolution();
  testIrResampleAndLfe();
  testUpmix();
  testRingBuffer();
  testResampler();
  testResamplerLongStream();
  testResamplerAliasRejection();
  testHeadroom();
  testConditioner();
  testPeakLimiter();
  testSteeredUpmix();
  testAmbience();
  testLossyProfile();
  printf(failures ? "\n%d FAILURES\n" : "\nALL ENGINE CORE TESTS PASSED\n", failures);
  return failures ? 1 : 0;
}
