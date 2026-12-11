#include "openatmos/upmixer.hpp"
#include <algorithm>
#include <cmath>
namespace openatmos {
void StereoUpmixer::setWidth(float value) noexcept { width_.store(std::clamp(value,0.0f,2.0f),std::memory_order_relaxed); }
void StereoUpmixer::processBlock(const float* l,const float* r,float* const* o,std::size_t n) noexcept {
  if(!l||!r||!o||n>maxBlock_) return;
  const float width=width_.load(std::memory_order_relaxed), inv=0.70710678f;
  for(std::size_t i=0;i<n;++i) {
    const float mid=(l[i]+r[i])*0.5f, side=(l[i]-r[i])*0.5f*width;
    const float ambient=side*0.35f;
    if(o[0]) o[0][i]=l[i];
    if(o[1]) o[1][i]=r[i];
    if(o[2]) o[2][i]=mid*0.70710678f;
    if(o[3]) o[3][i]=mid*0.08f;
    if(o[4]) o[4][i]=ambient;
    if(o[5]) o[5][i]=-ambient;
    if(o[6]) o[6][i]=ambient*0.55f;
    if(o[7]) o[7][i]=-ambient*0.55f;
    const float height=(mid*0.22f+side*0.12f)*inv;
    if(o[8]) o[8][i]=height;
    if(o[9]) o[9][i]=(mid*0.22f-side*0.12f)*inv;
    if(o[10]) o[10][i]=(mid*0.16f+side*0.1f)*inv;
    if(o[11]) o[11][i]=(mid*0.16f-side*0.1f)*inv;
  }
}
} // namespace openatmos
