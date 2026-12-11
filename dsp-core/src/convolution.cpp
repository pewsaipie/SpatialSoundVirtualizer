#include "openatmos/convolution.hpp"
#include <algorithm>
#include <limits>
namespace openatmos {
namespace { std::size_t nextPow2(std::size_t x) { std::size_t n=1; while(n<x && n <= std::numeric_limits<std::size_t>::max()/2) n <<= 1U; return n; } }
bool PartitionedConvolver::prepare(std::size_t block, std::size_t impulse) {
  if (!block || !impulse || block > (std::numeric_limits<std::size_t>::max()/2)) return false;
  maxBlock_=block; irLength_=impulse; fftSize_=nextPow2(block+impulse-1);
  if (fftSize_ < block+impulse-1 || !plan_.prepare(fftSize_)) return false;
  spectrum_.resize(fftSize_); filterSpectrum_.resize(fftSize_); scratch_.resize(fftSize_); history_.assign(impulse-1,0.0f); ir_.assign(impulse,0.0f); return true;
}
bool PartitionedConvolver::setImpulseResponse(const float* ir, std::size_t length) {
  if (!ir || !length || length > irLength_) return false;
  std::fill(ir_.begin(),ir_.end(),0.0f); std::copy(ir,ir+length,ir_.begin());
  std::fill(filterSpectrum_.begin(),filterSpectrum_.end(),std::complex<float>{});
  for(std::size_t i=0;i<ir_.size();++i) filterSpectrum_[i]={ir_[i],0.0f};
  plan_.transform(filterSpectrum_.data(),false); return true;
}
void PartitionedConvolver::reset() noexcept { std::fill(history_.begin(),history_.end(),0.0f); }
void PartitionedConvolver::processBlock(const float* in,float* out,std::size_t frames) noexcept {
  if (!in || !out || frames>maxBlock_) return;
  std::fill(scratch_.begin(),scratch_.end(),std::complex<float>{});
  for(std::size_t i=0;i<history_.size();++i) scratch_[i]={history_[i],0};
  for(std::size_t i=0;i<frames;++i) scratch_[history_.size()+i]={in[i],0};
  plan_.transform(scratch_.data(),false);
  std::copy(scratch_.begin(),scratch_.end(),spectrum_.begin());
  for(std::size_t i=0;i<fftSize_;++i) spectrum_[i]*=filterSpectrum_[i];
  plan_.transform(spectrum_.data(),true);
  for(std::size_t i=0;i<frames;++i) out[i]=spectrum_[history_.size()+i].real();
  if (!history_.empty() && frames) {
    const std::size_t h = history_.size();
    if (frames >= h) {
      std::copy(in + (frames - h), in + frames, history_.begin());
    } else {
      std::move(history_.begin() + static_cast<std::ptrdiff_t>(frames), history_.end(), history_.begin());
      std::copy(in, in + frames, history_.end() - static_cast<std::ptrdiff_t>(frames));
    }
  }
}
} // namespace openatmos
