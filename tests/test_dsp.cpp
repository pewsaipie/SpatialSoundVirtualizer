#include "openatmos/convolution.hpp"
#include "openatmos/renderer.hpp"
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
namespace { std::atomic<bool> countAlloc{false}; std::atomic<unsigned long> allocs{0}; void check(bool ok,const char* what){if(!ok){std::cerr<<"FAIL: "<<what<<'\n';std::exit(1);}} }
void* operator new(std::size_t n){if(countAlloc.load(std::memory_order_relaxed))allocs.fetch_add(1,std::memory_order_relaxed);if(void*p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void* operator new[](std::size_t n){if(countAlloc.load(std::memory_order_relaxed))allocs.fetch_add(1,std::memory_order_relaxed);if(void*p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void operator delete(void*p) noexcept{std::free(p);} void operator delete[](void*p) noexcept{std::free(p);} void operator delete(void*p,std::size_t) noexcept{std::free(p);} void operator delete[](void*p,std::size_t) noexcept{std::free(p);}
int main(){
 openatmos::PartitionedConvolver c;check(c.prepare(16,8),"convolver prepare");const float ir[]={1.0f};check(c.setImpulseResponse(ir,1),"set impulse");float in[16]{},out[16]{};in[0]=1.0f;c.processBlock(in,out,16);check(std::abs(out[0]-1)<1e-5f,"impulse identity at zero");for(int i=1;i<16;++i)check(std::abs(out[i])<1e-5f,"identity tail zero");
 const float taps[]={0.5f,0.25f,-0.125f};check(c.setImpulseResponse(taps,3),"set FIR");c.reset();float b1[16]{},o1[16]{};b1[0]=1;c.processBlock(b1,o1,16);check(std::abs(o1[0]-.5f)<1e-5f&&std::abs(o1[1]-.25f)<1e-5f&&std::abs(o1[2]+.125f)<1e-5f,"clean impulse convolution");c.reset();float edgeIn[16]{},edgeOut[16]{},nextIn[16]{},nextOut[16]{};edgeIn[15]=1;c.processBlock(edgeIn,edgeOut,16);c.processBlock(nextIn,nextOut,16);check(std::abs(edgeOut[15]-.5f)<1e-5f&&std::abs(nextOut[0]-.25f)<1e-5f&&std::abs(nextOut[1]+.125f)<1e-5f,"convolution history across blocks");
 openatmos::Renderer r;for(double rate:{44100.0,48000.0,96000.0})check(r.prepare({rate,32,8}),"supported rates prepare");check(!r.prepare({32000.0,32,8}),"unsupported rate rejected");check(r.prepare({48000.0,32,8}),"prepare renderer");float l[16]{},rr[16]{},ol[16]{},orr[16]{};l[0]=rr[0]=0.1f;const openatmos::StereoBlock block{l,rr,ol,orr,16};countAlloc.store(true,std::memory_order_relaxed);r.processBlock(block);countAlloc.store(false,std::memory_order_relaxed);check(allocs.load()==0,"renderer processBlock performs zero allocations");
 std::cout<<"All DSP tests passed.\n";return 0;
}
