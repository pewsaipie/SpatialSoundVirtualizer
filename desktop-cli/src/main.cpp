#include "openatmos/renderer.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
namespace {
struct Wav { std::uint32_t rate=0,channels=0,bits=0,format=0; std::vector<float> samples; };
std::uint16_t u16(const unsigned char*p){return static_cast<std::uint16_t>(p[0]|(p[1]<<8U));}
std::uint32_t u32(const unsigned char*p){return static_cast<std::uint32_t>(p[0])|(static_cast<std::uint32_t>(p[1])<<8U)|(static_cast<std::uint32_t>(p[2])<<16U)|(static_cast<std::uint32_t>(p[3])<<24U);}
bool readWav(const std::string& path,Wav& w){
 std::ifstream f(path,std::ios::binary); if(!f)return false; unsigned char h[12];f.read(reinterpret_cast<char*>(h),12);if(!f||std::memcmp(h,"RIFF",4)||std::memcmp(h+8,"WAVE",4))return false;
 std::vector<unsigned char> data; bool fmt=false;
 while(f){unsigned char ch[8];f.read(reinterpret_cast<char*>(ch),8);if(!f)break;const auto n=u32(ch+4);if(n>512U*1024U*1024U)return false;
  if(!std::memcmp(ch,"fmt ",4)){std::vector<unsigned char>b(n);f.read(reinterpret_cast<char*>(b.data()),n);if(n<16)return false;w.format=u16(b.data());w.channels=u16(b.data()+2);w.rate=u32(b.data()+4);w.bits=u16(b.data()+14);fmt=true;}
  else if(!std::memcmp(ch,"data",4)){data.resize(n);f.read(reinterpret_cast<char*>(data.data()),n);}
  else f.seekg(n,std::ios::cur);
  if(n&1U)f.seekg(1,std::ios::cur);
 }
 if(!fmt||data.empty()||w.channels<2||w.channels>8||!w.rate||!(w.format==1||w.format==3))return false;
 const std::size_t bytes=w.bits/8;if(!bytes||bytes>4||data.size()%(bytes*w.channels))return false;
 const std::size_t count=data.size()/bytes; w.samples.resize(count);
 for(std::size_t i=0;i<count;++i){const auto*p=data.data()+i*bytes;float v=0;
  if(w.format==3&&w.bits==32)std::memcpy(&v,p,4);
  else if(w.format==1&&w.bits==16)v=static_cast<std::int16_t>(u16(p))/32768.0f;
  else if(w.format==1&&w.bits==24){int x=static_cast<int>(p[0])|(static_cast<int>(p[1])<<8)|(static_cast<int>(p[2])<<16);if(x&0x800000)x|=~0xffffff;v=static_cast<float>(x)/8388608.0f;}
  else if(w.format==1&&w.bits==32)v=static_cast<float>(static_cast<std::int32_t>(u32(p)))/2147483648.0f;else return false;
  w.samples[i]=std::clamp(v,-1.0f,1.0f);
 }
 return true;
}
void put16(std::ofstream&f,std::uint16_t v){char b[2]={static_cast<char>(v),static_cast<char>(v>>8U)};f.write(b,2);}
void put32(std::ofstream&f,std::uint32_t v){char b[4]={static_cast<char>(v),static_cast<char>(v>>8U),static_cast<char>(v>>16U),static_cast<char>(v>>24U)};f.write(b,4);}
bool writeWav(const std::string&p,const std::vector<float>&l,const std::vector<float>&r,std::uint32_t rate){if(l.size()!=r.size()||l.size()>(std::numeric_limits<std::uint32_t>::max()-36)/4)return false;std::ofstream f(p,std::ios::binary);if(!f)return false;f.write("RIFF",4);put32(f,36+static_cast<std::uint32_t>(l.size()*4));f.write("WAVEfmt ",8);put32(f,16);put16(f,1);put16(f,2);put32(f,rate);put32(f,rate*4);put16(f,4);put16(f,16);f.write("data",4);put32(f,static_cast<std::uint32_t>(l.size()*4));for(std::size_t i=0;i<l.size();++i){const auto left=static_cast<std::int16_t>(std::lrint(std::clamp(l[i],-1.0f,1.0f)*32767.0f));const auto right=static_cast<std::int16_t>(std::lrint(std::clamp(r[i],-1.0f,1.0f)*32767.0f));put16(f,static_cast<std::uint16_t>(left));put16(f,static_cast<std::uint16_t>(right));}return static_cast<bool>(f);}
}
int main(int argc,char**argv){if(argc<3||argc>4){std::cerr<<"Usage: openatmos-render input.wav output.wav [hrtf.sofa]\n";return 2;}Wav in;if(!readWav(argv[1],in)){std::cerr<<"Unsupported/invalid WAV (expected PCM 16/24/32-bit or float32, 2+ channels).\n";return 1;}if(in.rate!=44100&&in.rate!=48000&&in.rate!=96000){std::cerr<<"Supported sample rates: 44100, 48000, 96000 Hz.\n";return 1;}
 const std::size_t frames=in.samples.size()/in.channels;std::vector<float> left(frames),right(frames),outL(frames),outR(frames);for(std::size_t i=0;i<frames;++i){const auto* s=in.samples.data()+i*in.channels;left[i]=s[0];right[i]=s[1];if(in.channels>=3){left[i]+=s[2]*0.70710678f;right[i]+=s[2]*0.70710678f;}if(in.channels>=4){left[i]+=s[3]*0.31622777f;right[i]+=s[3]*0.31622777f;}if(in.channels==6){left[i]+=s[4]*0.70710678f;right[i]+=s[5]*0.70710678f;}else if(in.channels>=8){left[i]+=(s[4]+s[6])*0.5f;right[i]+=(s[5]+s[7])*0.5f;}}
 openatmos::Renderer renderer;if(!renderer.prepare({static_cast<double>(in.rate),512,1024})){std::cerr<<"DSP prepare failed.\n";return 1;}if(argc==4){char sofaError[256]{};if(!renderer.loadSofa(argv[3],sofaError,sizeof(sofaError))){std::cerr<<"Could not load SOFA: "<<sofaError<<'\n';return 1;}}
 constexpr std::size_t block=512;const auto start=std::chrono::steady_clock::now();for(std::size_t pos=0;pos<frames;pos+=block){const auto n=std::min(block,frames-pos);renderer.processBlock({left.data()+pos,right.data()+pos,outL.data()+pos,outR.data()+pos,n});}const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();if(!writeWav(argv[2],outL,outR,in.rate)){std::cerr<<"Failed writing output WAV.\n";return 1;}const double audioSec=static_cast<double>(frames)/in.rate;std::cout<<"Rendered "<<frames<<" frames at "<<in.rate<<" Hz in "<<elapsed<<" s; RTF="<<(audioSec>0?elapsed/audioSec:0)<<"x (target <0.05x).\n";return 0;}
