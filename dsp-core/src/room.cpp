#include "openatmos/room.hpp"
#include <algorithm>
#include <cmath>
namespace openatmos {
bool RoomEngine::prepare(double rate,std::size_t) {
  if(rate<8000.0||rate>192000.0) return false;
  constexpr double seconds[8]={0.0297,0.0371,0.0411,0.0437,0.0531,0.0593,0.0617,0.0711};
  for(std::size_t i=0;i<8;++i){ const auto length=static_cast<std::size_t>(rate*seconds[i]); delays_[i].assign(std::max<std::size_t>(length,2),0.0f); positions_[i]=0; }
  return true;
}
void RoomEngine::setRoomSize(float v) noexcept { roomSize_.store(std::clamp(v,0.0f,1.0f),std::memory_order_relaxed); }
void RoomEngine::setWet(float v) noexcept { wet_.store(std::clamp(v,0.0f,1.0f),std::memory_order_relaxed); }
void RoomEngine::reset() noexcept { for(auto& d:delays_) std::fill(d.begin(),d.end(),0.0f); positions_.fill(0); }
void RoomEngine::processBlock(float* const* ch,std::size_t count,std::size_t frames) noexcept {
  if(!ch||count==0) return;
  const float wet=wet_.load(std::memory_order_relaxed), feedback=0.35f+roomSize_.load(std::memory_order_relaxed)*0.58f;
  for(std::size_t n=0;n<frames;++n){ float input=0; for(std::size_t c=0;c<count;++c) if(ch[c]) input+=ch[c][n]; input/=static_cast<float>(count);
    float sum=0; for(std::size_t d=0;d<8;++d){ auto& line=delays_[d]; if(line.empty()) continue; const float delayed=line[positions_[d]]; line[positions_[d]]=input*0.125f+delayed*feedback; positions_[d]=(positions_[d]+1)%line.size(); sum+=(d&1U)?-delayed:delayed; }
    const float tail=sum*(0.125f*wet); for(std::size_t c=0;c<count;++c) if(ch[c]) ch[c][n]+=tail;
  }
}
} // namespace openatmos
