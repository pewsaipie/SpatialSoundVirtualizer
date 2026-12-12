#include "openatmos/limiter.hpp"
#include <algorithm>
#include <cmath>
namespace openatmos {
bool Limiter::prepare(double rate,std::size_t block) noexcept { if(rate<=0||block==0) return false; releaseCoeff_=static_cast<float>(std::exp(-1.0/(rate*0.08))); gain_=1.0f; return true; }
void Limiter::setThresholdDb(float db) noexcept { db=std::clamp(db,-60.0f,0.0f); threshold_.store(std::pow(10.0f,db/20.0f),std::memory_order_relaxed); }
void Limiter::processBlock(float* const* ch,std::size_t count,std::size_t frames) noexcept {
  if(!ch) return;
  const float threshold=threshold_.load(std::memory_order_relaxed);
  for(std::size_t i=0;i<frames;++i){ float peak=0; for(std::size_t c=0;c<count;++c) if(ch[c]) peak=std::max(peak,std::abs(ch[c][i]));
    const float target=peak>threshold?threshold/peak:1.0f; if(target<gain_) gain_=target; else gain_=1.0f-(1.0f-gain_)*releaseCoeff_;
    for(std::size_t c=0;c<count;++c) if(ch[c]) ch[c][i]*=gain_;
  }
}
} // namespace openatmos
