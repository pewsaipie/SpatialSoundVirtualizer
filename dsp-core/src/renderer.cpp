#include "openatmos/renderer.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#if defined(OPENATMOS_HAS_MYSOFA)
#include <mysofa.h>
#endif
namespace openatmos {
bool Renderer::prepare(const PrepareConfig& c) {
  if(c.sampleRate!=44100.0&&c.sampleRate!=48000.0&&c.sampleRate!=96000.0) return false;
  if(!c.maxBlockSize||!c.hrtfTaps) return false;
  maxBlock_=c.maxBlockSize; hrtfTaps_=c.hrtfTaps; sampleRate_=static_cast<float>(c.sampleRate); upmixer_.prepare(maxBlock_);
  if(!room_.prepare(c.sampleRate,maxBlock_)||!limiter_.prepare(c.sampleRate,maxBlock_)) return false;
  for(auto& b:speakerBuffers_) b.assign(maxBlock_,0.0f);
  for(auto& b:earBuffers_) b.assign(maxBlock_,0.0f);
  convolutionScratch_.assign(maxBlock_,0.0f);
  channelPtrs_.resize(kSpeakerCount);
  std::vector<float> identity(c.hrtfTaps,0.0f); identity[0]=1.0f;
  for(auto& conv:convolvers_) { if(!conv.prepare(maxBlock_,c.hrtfTaps)||!conv.setImpulseResponse(identity.data(),identity.size())) return false; }
  return true;
}
bool Renderer::loadSofa(const char* path, char* errorMessage, std::size_t errorCapacity) {
  const auto fail = [errorMessage, errorCapacity](const char* message) {
    if (errorMessage && errorCapacity) std::snprintf(errorMessage, errorCapacity, "%s", message);
    return false;
  };
#if defined(OPENATMOS_HAS_MYSOFA)
  if (!path || !*path) return fail("SOFA path is empty.");
  int taps = 0, err = 0;
  auto* sofa = mysofa_open(path, sampleRate_, &taps, &err);
  if (!sofa || err != 0) {
    if (sofa) mysofa_close(sofa);
    if (errorMessage && errorCapacity) std::snprintf(errorMessage, errorCapacity, "mysofa_open failed (error=%d, taps=%d).", err, taps);
    return false;
  }
  if (taps <= 0 || static_cast<std::size_t>(taps) > hrtfTaps_) {
    if (errorMessage && errorCapacity) std::snprintf(errorMessage, errorCapacity, "SOFA requires %d taps; renderer capacity is %zu.", taps, hrtfTaps_);
    mysofa_close(sofa);
    return false;
  }
  std::vector<float> left(static_cast<std::size_t>(taps)), right(static_cast<std::size_t>(taps));
  float dl = 0, dr = 0;
  // libmysofa/SOFA coordinates: +X is forward, +Y is the listener's left,
  // +Z is up. Azimuth is positive toward the left from the forward axis.
  constexpr float az[12] = {30,-30,0,0,110,-110,150,-150,30,-30,150,-150};
  constexpr float el[12] = {0,0,0,0,0,0,0,0,45,45,45,45};
  for (std::size_t s = 0; s < kSpeakerCount; ++s) {
    const float a = az[s] * 0.01745329252f, e = el[s] * 0.01745329252f;
    mysofa_getfilter_float(sofa, std::cos(e)*std::cos(a), std::cos(e)*std::sin(a), std::sin(e), left.data(), right.data(), &dl, &dr);
    if (!convolvers_[s*2].setImpulseResponse(left.data(), static_cast<std::size_t>(taps)) ||
        !convolvers_[s*2+1].setImpulseResponse(right.data(), static_cast<std::size_t>(taps))) {
      mysofa_close(sofa);
      return fail("Could not install SOFA impulse responses in the prepared renderer.");
    }
  }
  mysofa_close(sofa);
  if (errorMessage && errorCapacity) errorMessage[0] = '\0';
  return true;
#else
  (void)path;
  return fail("This executable was built without libmysofa support.");
#endif
}
void Renderer::processBlock(const StereoBlock& b) noexcept {
  if(!b.left||!b.right||!b.outLeft||!b.outRight||b.frames>maxBlock_) return;
  if(bypass_.load(std::memory_order_relaxed)){ std::copy(b.left,b.left+b.frames,b.outLeft); std::copy(b.right,b.right+b.frames,b.outRight); return; }
  for(std::size_t s=0;s<kSpeakerCount;++s) channelPtrs_[s]=speakerBuffers_[s].data();
  upmixer_.processBlock(b.left,b.right,channelPtrs_.data(),b.frames);
  room_.processBlock(channelPtrs_.data(),kSpeakerCount,b.frames);
  std::fill(earBuffers_[0].begin(),earBuffers_[0].begin()+static_cast<std::ptrdiff_t>(b.frames),0.0f);
  std::fill(earBuffers_[1].begin(),earBuffers_[1].begin()+static_cast<std::ptrdiff_t>(b.frames),0.0f);
  for(std::size_t s=0;s<kSpeakerCount;++s){
    convolvers_[s*2].processBlock(speakerBuffers_[s].data(),convolutionScratch_.data(),b.frames);
    for(std::size_t i=0;i<b.frames;++i) earBuffers_[0][i]+=convolutionScratch_[i]*0.28867513f;
    convolvers_[s*2+1].processBlock(speakerBuffers_[s].data(),convolutionScratch_.data(),b.frames);
    for(std::size_t i=0;i<b.frames;++i) earBuffers_[1][i]+=convolutionScratch_[i]*0.28867513f;
  }
  float* ears[2]={earBuffers_[0].data(),earBuffers_[1].data()}; limiter_.processBlock(ears,2,b.frames);
  std::copy(ears[0],ears[0]+b.frames,b.outLeft); std::copy(ears[1],ears[1]+b.frames,b.outRight);
}
} // namespace openatmos
