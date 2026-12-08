#include "Emoji.h"
#include <QtEndian>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <new>
#include <tuple>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define PUTGD_EMOJI_X86_SIMD 1
#include <immintrin.h>
#define PUTGD_EMOJI_TARGET_AVX2 __attribute__((target("avx2,fma")))
#endif

namespace putgd::ocr {
namespace {
// A pixel is colour when its channels differ by this much, and part of a colour
// core only inside a 2x2 block of colour pixels: the one-pixel colour fringes
// of subpixel-rendered text never are.
constexpr int chromaMinimum=32;
// A channel this far from the background is ink.
constexpr int inkMinimum=28;
// A glyph's background is the commonest colour around it; below this share of
// the pixels around it the glyph is not on a flat background (a photo, a
// gradient), and text with emoji always is.
constexpr double flatShare=0.35;
// How far a box may grow past its colour core, as a share of the core's larger side.
constexpr double growShare=0.3;

#ifdef PUTGD_EMOJI_X86_SIMD
bool hasAvx2(){
 static const bool ok=[]{
  __builtin_cpu_init();
  return __builtin_cpu_supports("avx2")!=0&&__builtin_cpu_supports("fma")!=0;
 }();
 return ok;
}
#endif

quint32 u32(const uint8_t* p){return qFromLittleEndian<quint32>(p);}
quint16 u16(const uint8_t* p){return qFromLittleEndian<quint16>(p);}

// Large working buffers come straight from the kernel and go straight back. A
// large block that went through malloc would, once freed, raise glibc's mmap
// threshold for the rest of the job, and Tesseract's own buffers after this
// pass would then be served from the heap, which keeps what it is given.
template<class T> struct Pages {
 using value_type=T;
 static constexpr size_t large=64*1024;
 Pages()=default;
 template<class U> Pages(const Pages<U>&){}
 T* allocate(size_t n){
  const size_t bytes=n*sizeof(T);
  if(bytes<large)return static_cast<T*>(::operator new(bytes));
  void* p=::mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
  if(p==MAP_FAILED)throw std::bad_alloc();
  return static_cast<T*>(p);
 }
 void deallocate(T* p,size_t n){const size_t bytes=n*sizeof(T);if(bytes<large)::operator delete(p);else ::munmap(p,bytes);}
 template<class U> bool operator==(const Pages<U>&)const{return true;}
};
template<class T> using Buffer=std::vector<T,Pages<T>>;

// Tiny insertion sort for fixed-size small arrays (<= 8 elements); faster than
// std::sort and avoids GCC's false -Warray-bounds inside __introsort_loop.
template<class It,class Comp>
inline void smallSort(It first,It last,Comp comp){
 for(It i=first+1;i<last;++i){
  auto val=*i;
  It j=i;
  while(j>first&&comp(val,*(j-1))){*j=*(j-1);--j;}
  *j=val;
 }
}

struct Box {
 int x0=0,y0=0,x1=-1,y1=-1;  // inclusive
 int width()const{return x1-x0+1;}
 int height()const{return y1-y0+1;}
 int side()const{return std::max(width(),height());}
 bool operator<(const Box& o)const{return std::tie(x0,y0,x1,y1)<std::tie(o.x0,o.y0,o.x1,o.y1);}
 bool operator==(const Box& o)const{return x0==o.x0&&y0==o.y0&&x1==o.x1&&y1==o.y1;}
};
struct Colour { double r=255,g=255,b=255; };

// Exact integer bounds equivalent to std::abs(p[c] - bg.c) > inkMinimum for
// every byte p[c] in [0, 255]: p[c] <= lo[c] || p[c] >= hi[c].
struct InkBounds {
 int lo[3]={-1,-1,-1};
 int hi[3]={256,256,256};
 uint8_t loLim[3]={0,0,0};
 uint8_t hiLim[3]={255,255,255};
 static InkBounds of(const Colour& bg){
  InkBounds b;
  const double c[3]={bg.r,bg.g,bg.b};
  for(int k=0;k<3;++k){
   b.lo[k]=int(std::ceil(c[k]-double(inkMinimum)))-1;
   b.hi[k]=int(std::floor(c[k]+double(inkMinimum)))+1;
   b.loLim[k]=b.lo[k]<0?uint8_t(0):uint8_t(std::min(255,b.lo[k]+1));
   b.hiLim[k]=b.hi[k]>255?uint8_t(255):uint8_t(std::max(0,b.hi[k]-1));
  }
  return b;
 }
 inline bool isInk(const uint8_t* p)const{
  return p[0]<=lo[0]||p[0]>=hi[0]||p[1]<=lo[1]||p[1]>=hi[1]||p[2]<=lo[2]||p[2]>=hi[2];
 }
};

inline bool colour(const uint8_t* p){
 const uint8_t r=p[0],g=p[1],b=p[2];
 const uint8_t mx=r>g?(r>b?r:b):(g>b?g:b);
 const uint8_t mn=r<g?(r<b?r:b):(g<b?g:b);
 return int(mx)-int(mn)>=chromaMinimum;
}

inline int differencesSse2(const uint8_t* a,const uint8_t* b,int bytes){
#if defined(__SSE2__)
 __m128i sum=_mm_setzero_si128();
 for(int i=0;i<bytes;i+=16)sum=_mm_add_epi64(sum,_mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+i)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+i))));
 return _mm_cvtsi128_si32(sum)+_mm_cvtsi128_si32(_mm_unpackhi_epi64(sum,sum));
#else
 int sum=0;for(int i=0;i<bytes;++i)sum+=std::abs(int(a[i])-int(b[i]));
 return sum;
#endif
}

// 80-byte exact 5x5 (2x2-pixel block) summary for a 10x10 RGB image (300 bytes -> 75 bytes + 5 zero bytes).
// Each block byte q = avg(avg(p00, p10), avg(p01, p11)) satisfies 0 <= 4*q - sum <= 4,
// so by the triangle inequality: D_10(A, B) >= 4 * SAD_80(sum(A), sum(B)) - 300.
constexpr int summary5x5Stride=80;
constexpr int summary5x5Slack=75*4;

inline void computeSummary5x5Scalar(const uint8_t* rgb,uint8_t* out80){
 uint8_t* dst=out80;
 for(int by=0;by<5;++by){
  const uint8_t* r0=rgb+(2*by)*30;
  const uint8_t* r1=rgb+(2*by+1)*30;
  for(int bx=0;bx<5;++bx){
   const uint8_t* p0=r0+bx*6;
   const uint8_t* p1=r1+bx*6;
   for(int c=0;c<3;++c){
    const int u=(int(p0[c])+int(p1[c])+1)>>1;
    const int v=(int(p0[3+c])+int(p1[3+c])+1)>>1;
    dst[c]=uint8_t((u+v+1)>>1);
   }
   dst+=3;
  }
 }
 out80[75]=0;out80[76]=0;out80[77]=0;out80[78]=0;out80[79]=0;
}

#ifdef PUTGD_EMOJI_X86_SIMD
PUTGD_EMOJI_TARGET_AVX2
inline void computeSummary5x5Avx2(const uint8_t* rgb,uint8_t* out80){
 // For each 2-row band (30 bytes per row), vertical avg_epu8 gives 30 bytes (10 RGB pixels),
 // then pshufb + avg_epu8 averages pixel pairs (0,1),(2,3),(4,5),(6,7),(8,9) into 15 bytes.
 const __m128i mEven0=_mm_setr_epi8(0,1,2, 6,7,8, 12,13,14, -1,-1,-1,-1,-1,-1,-1);
 const __m128i mOdd0 =_mm_setr_epi8(3,4,5, 9,10,11, 15,-1,-1, -1,-1,-1,-1,-1,-1,-1);
 const __m128i mEven1=_mm_setr_epi8(-1,-1,-1,-1,-1,-1,-1,-1,-1, 2,3,4, 8,9,10,-1);
 const __m128i mOdd1 =_mm_setr_epi8(-1,-1,-1,-1,-1,-1,-1,0,1, 5,6,7, 11,12,13,-1);
 for(int by=0;by<5;++by){
  const uint8_t* r0=rgb+(2*by)*30;
  const uint8_t* r1=rgb+(2*by+1)*30;
  // v0 covers bytes 0..15, v1 covers bytes 16..31 (rgb has >= 20 trailing padding bytes).
  const __m128i v0=_mm_avg_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(r0)),
                                _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1)));
  const __m128i v1=_mm_avg_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(r0+16)),
                                _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1+16)));
  const __m128i ev=_mm_or_si128(_mm_shuffle_epi8(v0,mEven0),_mm_shuffle_epi8(v1,mEven1));
  const __m128i od=_mm_or_si128(_mm_shuffle_epi8(v0,mOdd0),_mm_shuffle_epi8(v1,mOdd1));
  const __m128i avg=_mm_avg_epu8(ev,od);
  // Store 16 bytes (15 valid + byte 15 overwritten by next band or zeroed at end).
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out80+by*15),avg);
 }
 out80[75]=0;out80[76]=0;out80[77]=0;out80[78]=0;out80[79]=0;
}

PUTGD_EMOJI_TARGET_AVX2
inline int differencesAvx2(const uint8_t* a,const uint8_t* b,int bytes){
 __m256i sum=_mm256_setzero_si256();
 for(int i=0;i<bytes;i+=32)
  sum=_mm256_add_epi64(sum,_mm256_sad_epu8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a+i)),_mm256_loadu_si256(reinterpret_cast<const __m256i*>(b+i))));
 const __m128i lo=_mm256_castsi256_si128(sum),hi=_mm256_extracti128_si256(sum,1);
 const __m128i s=_mm_add_epi64(lo,hi);
 return _mm_cvtsi128_si32(s)+_mm_cvtsi128_si32(_mm_unpackhi_epi64(s,s));
}

// Early-exit 320-byte SAD: checks midpoint (160 bytes) against bound before reading the second half.
PUTGD_EMOJI_TARGET_AVX2
inline int differencesBoundedAvx2(const uint8_t* a,const uint8_t* b,int bytes,int bound){
 if(bytes==320&&bound<INT_MAX){
  __m256i sum=_mm256_setzero_si256();
  for(int i=0;i<160;i+=32)
   sum=_mm256_add_epi64(sum,_mm256_sad_epu8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a+i)),_mm256_loadu_si256(reinterpret_cast<const __m256i*>(b+i))));
  const __m128i lo0=_mm256_castsi256_si128(sum),hi0=_mm256_extracti128_si256(sum,1);
  const __m128i s0=_mm_add_epi64(lo0,hi0);
  const int half=_mm_cvtsi128_si32(s0)+_mm_cvtsi128_si32(_mm_unpackhi_epi64(s0,s0));
  if(half>bound)return half;
  for(int i=160;i<320;i+=32)
   sum=_mm256_add_epi64(sum,_mm256_sad_epu8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a+i)),_mm256_loadu_si256(reinterpret_cast<const __m256i*>(b+i))));
  const __m128i lo1=_mm256_castsi256_si128(sum),hi1=_mm256_extracti128_si256(sum,1);
  const __m128i s1=_mm_add_epi64(lo1,hi1);
  return _mm_cvtsi128_si32(s1)+_mm_cvtsi128_si32(_mm_unpackhi_epi64(s1,s1));
 }
 return differencesAvx2(a,b,bytes);
}

PUTGD_EMOJI_TARGET_AVX2
inline void deinterleaveRgb16(const uint8_t* p,__m128i& r,__m128i& g,__m128i& b){
 const __m128i v0=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
 const __m128i v1=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+16));
 const __m128i v2=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+32));
 const __m128i mR0=_mm_setr_epi8(0,3,6,9,12,15,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1);
 const __m128i mR1=_mm_setr_epi8(-1,-1,-1,-1,-1,-1,2,5,8,11,14,-1,-1,-1,-1,-1);
 const __m128i mR2=_mm_setr_epi8(-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,1,4,7,10,13);
 const __m128i mG0=_mm_setr_epi8(1,4,7,10,13,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1);
 const __m128i mG1=_mm_setr_epi8(-1,-1,-1,-1,-1,0,3,6,9,12,15,-1,-1,-1,-1,-1);
 const __m128i mG2=_mm_setr_epi8(-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,2,5,8,11,14);
 const __m128i mB0=_mm_setr_epi8(2,5,8,11,14,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1);
 const __m128i mB1=_mm_setr_epi8(-1,-1,-1,-1,-1,1,4,7,10,13,-1,-1,-1,-1,-1,-1);
 const __m128i mB2=_mm_setr_epi8(-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,0,3,6,9,12,15);
 r=_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0,mR0),_mm_shuffle_epi8(v1,mR1)),_mm_shuffle_epi8(v2,mR2));
 g=_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0,mG0),_mm_shuffle_epi8(v1,mG1)),_mm_shuffle_epi8(v2,mG2));
 b=_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0,mB0),_mm_shuffle_epi8(v1,mB1)),_mm_shuffle_epi8(v2,mB2));
}

PUTGD_EMOJI_TARGET_AVX2
void saturateColourRowAvx2(const uint8_t* p,uint8_t* out,int w){
 const __m128i thresh=_mm_set1_epi8(chromaMinimum);
 int x=0;
 for(;x+16<=w;x+=16){
  __m128i r,g,b;
  deinterleaveRgb16(p+3*x,r,g,b);
  const __m128i mx=_mm_max_epu8(_mm_max_epu8(r,g),b);
  const __m128i mn=_mm_min_epu8(_mm_min_epu8(r,g),b);
  const __m128i diff=_mm_sub_epi8(mx,mn);
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out+x),_mm_cmpeq_epi8(_mm_max_epu8(diff,thresh),diff));
 }
 for(;x<w;++x)out[x]=colour(p+3*x)?uint8_t(0xFF):uint8_t(0);
}

PUTGD_EMOJI_TARGET_AVX2
void saturateInsideRowAvx2(const uint8_t* p,uint8_t* out,int w,const InkBounds& ib){
 const __m128i thresh=_mm_set1_epi8(chromaMinimum);
 const __m128i lo0=_mm_set1_epi8(char(ib.loLim[0])),lo1=_mm_set1_epi8(char(ib.loLim[1])),lo2=_mm_set1_epi8(char(ib.loLim[2]));
 const __m128i hi0=_mm_set1_epi8(char(ib.hiLim[0])),hi1=_mm_set1_epi8(char(ib.hiLim[1])),hi2=_mm_set1_epi8(char(ib.hiLim[2]));
 const __m128i zero=_mm_setzero_si128();
 int x=0;
 for(;x+16<=w;x+=16){
  __m128i r,g,b;
  deinterleaveRgb16(p+3*x,r,g,b);
  const __m128i mx=_mm_max_epu8(_mm_max_epu8(r,g),b);
  const __m128i mn=_mm_min_epu8(_mm_min_epu8(r,g),b);
  const __m128i diff=_mm_sub_epi8(mx,mn);
  const __m128i colMask=_mm_cmpeq_epi8(_mm_max_epu8(diff,thresh),diff);
  const __m128i d=_mm_or_si128(
   _mm_or_si128(_mm_subs_epu8(lo0,r),_mm_subs_epu8(r,hi0)),
   _mm_or_si128(_mm_or_si128(_mm_subs_epu8(lo1,g),_mm_subs_epu8(g,hi1)),
                _mm_or_si128(_mm_subs_epu8(lo2,b),_mm_subs_epu8(b,hi2))));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out+x),_mm_andnot_si128(_mm_cmpeq_epi8(d,zero),colMask));
 }
 for(;x<w;++x)out[x]=(colour(p+3*x)&&ib.isInk(p+3*x))?uint8_t(0xFF):uint8_t(0);
}

PUTGD_EMOJI_TARGET_AVX2
void coreRowAvx2(const uint8_t* above,const uint8_t* below,const uint8_t* blockAbove,uint8_t* block,uint8_t* core,int w){
 int x=0;
 for(;x+32<=w;x+=32){
  const __m256i a0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(above+x));
  const __m256i a1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(above+x+1));
  const __m256i b0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(below+x));
  const __m256i b1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(below+x+1));
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(block+x),_mm256_and_si256(_mm256_and_si256(a0,a1),_mm256_and_si256(b0,b1)));
 }
 for(;x+1<w;++x)block[x]=above[x]&above[x+1]&below[x]&below[x+1];
 block[w-1]=0;
 x=0;
 for(;x+32<=w;x+=32){
  const __m256i ba0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(blockAbove+x));
  const __m256i ba1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(blockAbove+x-1));
  const __m256i bk0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(block+x));
  const __m256i bk1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(block+x-1));
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(core+x),_mm256_or_si256(_mm256_or_si256(ba0,bk0),_mm256_or_si256(ba1,bk1)));
 }
 for(;x<w;++x)core[x]=blockAbove[x]|block[x]|blockAbove[x-1]|block[x-1];
}
#endif

void coreRowSse2(const uint8_t* above,const uint8_t* below,const uint8_t* blockAbove,uint8_t* block,uint8_t* core,int w){
 int x=0;
#if defined(__SSE2__)
 for(;x+16<=w;x+=16){
  const __m128i a0=_mm_loadu_si128(reinterpret_cast<const __m128i*>(above+x));
  const __m128i a1=_mm_loadu_si128(reinterpret_cast<const __m128i*>(above+x+1));
  const __m128i b0=_mm_loadu_si128(reinterpret_cast<const __m128i*>(below+x));
  const __m128i b1=_mm_loadu_si128(reinterpret_cast<const __m128i*>(below+x+1));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(block+x),_mm_and_si128(_mm_and_si128(a0,a1),_mm_and_si128(b0,b1)));
 }
#endif
 for(;x+1<w;++x)block[x]=above[x]&above[x+1]&below[x]&below[x+1];
 block[w-1]=0;
 x=0;
#if defined(__SSE2__)
 for(;x+16<=w;x+=16){
  const __m128i ba0=_mm_loadu_si128(reinterpret_cast<const __m128i*>(blockAbove+x));
  const __m128i ba1=_mm_loadu_si128(reinterpret_cast<const __m128i*>(blockAbove+x-1));
  const __m128i bk0=_mm_loadu_si128(reinterpret_cast<const __m128i*>(block+x));
  const __m128i bk1=_mm_loadu_si128(reinterpret_cast<const __m128i*>(block+x-1));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(core+x),_mm_or_si128(_mm_or_si128(ba0,bk0),_mm_or_si128(ba1,bk1)));
 }
#endif
 for(;x<w;++x)core[x]=blockAbove[x]|block[x]|blockAbove[x-1]|block[x-1];
}

struct Seeds {
 Buffer<int> parent;
 Buffer<Box> box;
 Buffer<int> pixels;
 int root(int a){while(parent[a]!=a){parent[a]=parent[parent[a]];a=parent[a];}return a;}
 void join(int a,int b){
  a=root(a);b=root(b);if(a==b)return;if(a>b)std::swap(a,b);
  parent[b]=a;auto& k=box[a];const auto& o=box[b];
  k={std::min(k.x0,o.x0),std::min(k.y0,o.y0),std::max(k.x1,o.x1),std::max(k.y1,o.y1)};pixels[a]+=pixels[b];
 }
};

bool scanSeeds(const ColourView& image,const Box& area,const InkBounds* insideBounds,int& runs,const std::function<bool()>& stop,Buffer<Box>& out){
 const int w=area.width(),h=area.height();
 const size_t rowBufSize=size_t(w)+33;
 Buffer<uint8_t> above(rowBufSize,0),below(rowBufSize,0),blockAbove(rowBufSize,0),block(rowBufSize,0),core(rowBufSize,0);
#ifdef PUTGD_EMOJI_X86_SIMD
 const bool avx2=hasAvx2();
#endif
 const auto saturate=[&](int y,Buffer<uint8_t>& row){
  const auto* p=image.row(area.y0+y)+3*area.x0;
  uint8_t* dst=row.data()+1;
  if(!insideBounds){
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2){saturateColourRowAvx2(p,dst,w);return;}
#endif
   for(int x=0;x<w;++x)dst[x]=colour(p+3*x)?uint8_t(0xFF):uint8_t(0);
  }else{
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2){saturateInsideRowAvx2(p,dst,w,*insideBounds);return;}
#endif
   for(int x=0;x<w;++x)dst[x]=(colour(p+3*x)&&insideBounds->isInk(p+3*x))?uint8_t(0xFF):uint8_t(0);
  }
 };
 struct Run { int x0,x1,label; };
 Buffer<Run> previous,current;Seeds seeds;bool complete=true;int released=0;
 saturate(0,above);
 for(int y=0;y<h;++y){
  if(stop&&y%64==0&&stop()){complete=false;break;}
  if(y+1<h)saturate(y+1,below);else std::fill(below.begin()+1,below.begin()+1+w,uint8_t(0));
#ifdef PUTGD_EMOJI_X86_SIMD
  if(avx2)coreRowAvx2(above.data()+1,below.data()+1,blockAbove.data()+1,block.data()+1,core.data()+1,w);
  else
#endif
  coreRowSse2(above.data()+1,below.data()+1,blockAbove.data()+1,block.data()+1,core.data()+1,w);
  current.clear();
  const uint8_t* cr=core.data()+1;
  for(int x=0;x<w;){
#if defined(__SSE2__)
   while(x+16<=w){
    const int mask=_mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cr+x)));
    if(mask!=0){x+=__builtin_ctz(unsigned(mask));break;}
    x+=16;
   }
   if(x>=w)break;
#endif
   if(!cr[x]){++x;continue;}
   const int start=x;
#if defined(__SSE2__)
   while(x+16<=w){
    const int mask=_mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cr+x)));
    if(mask!=0xFFFF){x+=__builtin_ctz(unsigned(~mask)&0xFFFFu);goto endRun;}
    x+=16;
   }
#endif
   while(x<w&&cr[x])++x;
#if defined(__SSE2__)
   endRun:;
#endif
   const int label=int(seeds.parent.size());--runs;
   seeds.parent.push_back(label);seeds.box.push_back({area.x0+start,area.y0+y,area.x0+x-1,area.y0+y});seeds.pixels.push_back(x-start);
   current.push_back({start,x-1,label});
  }
  for(size_t i=0,j=0;i<current.size();++i){
   while(j<previous.size()&&previous[j].x1<current[i].x0-1)++j;
   for(size_t k=j;k<previous.size()&&previous[k].x0<=current[i].x1+1;++k)seeds.join(current[i].label,previous[k].label);
  }
  std::swap(previous,current);std::swap(above,below);std::swap(blockAbove,block);
  if(runs<=0){complete=false;break;}
  if(image.done&&y-released>=64){image.done(area.y0+released,area.y0+y);released=y;}
 }
 if(image.done)image.done(area.y0+released,area.y0+h);
 for(int i=0;i<int(seeds.parent.size());++i)if(seeds.parent[i]==i&&seeds.pixels[i]>=4)out.push_back(seeds.box[i]);
 return complete;
}

Buffer<Box> group(Buffer<Box> seeds,int width,int height,int maximumSize,const std::function<bool()>& stop,bool& cut){
 std::sort(seeds.begin(),seeds.end(),[](const Box& a,const Box& b){return qint64(a.width())*a.height()>qint64(b.width())*b.height();});
 constexpr int cell=64;
 const int columns=width/cell+1,rows=height/cell+1;
 std::vector<std::vector<int>> grid(size_t(columns)*rows);
 const auto at=[&](int gx,int gy)->std::vector<int>*{return gx<0||gy<0||gx>=columns||gy>=rows?nullptr:&grid[size_t(gy)*columns+gx];};
 Buffer<Box> groups;
 const auto enter=[&](int index,const Box* before){
  const auto& g=groups[size_t(index)];
  for(int gy=g.y0/cell;gy<=g.y1/cell;++gy)for(int gx=g.x0/cell;gx<=g.x1/cell;++gx){
   if(before&&gx>=before->x0/cell&&gx<=before->x1/cell&&gy>=before->y0/cell&&gy<=before->y1/cell)continue;
   if(auto* c=at(gx,gy))c->push_back(index);
  }
 };
 for(size_t n=0;n<seeds.size();++n){
  if(stop&&n%4096==0&&stop()){cut=true;break;}
  const auto& s=seeds[n];
  const int cx=(s.x0+s.x1)/2/cell,cy=(s.y0+s.y1)/2/cell;int joined=-1;
  for(int gy=cy-1;gy<=cy+1&&joined<0;++gy)for(int gx=cx-1;gx<=cx+1&&joined<0;++gx){
   const auto* found=at(gx,gy);if(!found)continue;
   for(const int index:*found){
    const auto& g=groups[size_t(index)];const int m=std::max(1,int(0.15*g.side()));
    const int side=std::max(std::max(g.x1,s.x1)-std::min(g.x0,s.x0),std::max(g.y1,s.y1)-std::min(g.y0,s.y0))+1;
    if(s.x0>=g.x0-m&&s.x1<=g.x1+m&&s.y0>=g.y0-m&&s.y1<=g.y1+m&&side<=maximumSize){joined=index;break;}
   }
  }
  if(joined>=0){
   auto& g=groups[size_t(joined)];const Box before=g;
   g={std::min(g.x0,s.x0),std::min(g.y0,s.y0),std::max(g.x1,s.x1),std::max(g.y1,s.y1)};
   if(!(g==before))enter(joined,&before);
   continue;
  }
  groups.push_back(s);enter(int(groups.size())-1,nullptr);
 }
 return groups;
}

Colour background(const ColourView& image,const Box& b,double& share){
 const int s=b.side();
 const int x0=std::max(0,b.x0-s),y0=std::max(0,b.y0-s),x1=std::min(image.width-1,b.x1+s),y1=std::min(image.height-1,b.y1+s);
 struct Bin { int count=0;qint64 r=0,g=0,b=0; };
 thread_local std::vector<Bin> bins(4096);
 thread_local std::vector<int> used;
 used.clear();
 qint64 total=0;int mode=-1;
 const auto add=[&](const uint8_t* p){
  const int key=(p[0]>>4)<<8|(p[1]>>4)<<4|(p[2]>>4);
  auto& bin=bins[size_t(key)];
  if(bin.count==0)used.push_back(key);
  ++bin.count;bin.r+=p[0];bin.g+=p[1];bin.b+=p[2];++total;
  if(mode<0||bin.count>bins[size_t(mode)].count)mode=key;
 };
 for(int y=y0;y<=y1;++y){
  const auto* row=image.row(y);
  if(y<b.y0||y>b.y1){
   for(int x=x0;x<=x1;++x)add(row+3*x);
  }else{
   const int ix0=std::max(x0,b.x0),ix1=std::min(x1,b.x1);
   for(int x=x0;x<ix0;++x)add(row+3*x);
   for(int x=ix0;x<=ix1;++x){const auto* p=row+3*x;if(!colour(p))add(p);}
   for(int x=ix1+1;x<=x1;++x)add(row+3*x);
  }
 }
 Colour out;share=0;
 if(mode>=0&&total>0){
  const auto& m=bins[size_t(mode)];
  share=double(m.count)/double(total);
  out={double(m.r)/m.count,double(m.g)/m.count,double(m.b)/m.count};
 }
 for(const int key:used)bins[size_t(key)]={};
 return out;
}

Colour regionColour(const ColourView& image,const Box& b,double& share){
 struct Bin { qint64 count=0,r=0,g=0,b=0; };
 thread_local std::vector<Bin> bins(4096);
 std::vector<int> used;qint64 total=0;int mode=-1;int released=b.y0;
 for(int y=b.y0;y<=b.y1;y+=2){
  const auto* row=image.row(y);
  for(int x=b.x0;x<=b.x1;x+=2){
   const auto* p=row+3*x;const int key=(p[0]>>4)<<8|(p[1]>>4)<<4|(p[2]>>4);auto& bin=bins[size_t(key)];
   if(bin.count==0)used.push_back(key);
   ++bin.count;bin.r+=p[0];bin.g+=p[1];bin.b+=p[2];++total;
   if(mode<0||bin.count>bins[size_t(mode)].count)mode=key;
  }
  if(image.done&&y-released>=64){image.done(released,y);released=y;}
 }
 if(image.done)image.done(released,b.y1+1);
 Colour out;share=0;
 if(mode>=0&&total>0){const auto& m=bins[size_t(mode)];share=double(m.count)/double(total);out={double(m.r)/m.count,double(m.g)/m.count,double(m.b)/m.count};}
 for(const int key:used)bins[size_t(key)]={};
 return out;
}

Box grow(const ColourView& image,Box b,const Colour& bg){
 const InkBounds ib=InkBounds::of(bg);
 const int limit=int(growShare*b.side())+2;
 const int lx0=std::max(0,b.x0-limit),ly0=std::max(0,b.y0-limit),lx1=std::min(image.width-1,b.x1+limit),ly1=std::min(image.height-1,b.y1+limit);
 const auto column=[&](int x){for(int y=b.y0;y<=b.y1;++y)if(ib.isInk(image.row(y)+3*x))return true;return false;};
 const auto row=[&](int y){const auto* r=image.row(y);for(int x=b.x0;x<=b.x1;++x)if(ib.isInk(r+3*x))return true;return false;};
 for(bool changed=true;changed;){
  changed=false;
  if(b.x0>lx0&&column(b.x0-1)){--b.x0;changed=true;}
  if(b.x1<lx1&&column(b.x1+1)){++b.x1;changed=true;}
  if(b.y0>ly0&&row(b.y0-1)){--b.y0;changed=true;}
  if(b.y1<ly1&&row(b.y1+1)){++b.y1;changed=true;}
 }
 return b;
}

struct Taps { std::vector<int> first,count,offset;std::vector<float> weight; };
Taps makeTaps(int n,int m){
 Taps t;
 if(n<=0||m<=0)return t;
 t.first.reserve(size_t(n));t.count.reserve(size_t(n));t.offset.reserve(size_t(n));
 t.weight.reserve(size_t(m+n));
 for(int i=0;i<n;++i){
  const double start=double(i)*m/n,end=double(i+1)*m/n;
  const int a=int(start),b=std::min(m,int(std::ceil(end)));
  t.offset.push_back(int(t.weight.size()));
  t.first.push_back(a);t.count.push_back(b-a);
  for(int j=a;j<b;++j)t.weight.push_back(float((std::min(end,double(j+1))-std::max(start,double(j)))*n/m));
 }
 return t;
}
const Taps& taps(int n,int m){
 static const std::array<Taps,21> from20=[]{
  std::array<Taps,21> a;
  for(int i=1;i<=20;++i)a[size_t(i)]=makeTaps(i,20);
  return a;
 }();
 if(m==20&&n>=1&&n<=20)return from20[size_t(n)];
 static const std::array<Taps,201> to10=[]{
  std::array<Taps,201> a;
  for(int k=1;k<=200;++k)a[size_t(k)]=makeTaps(10,k);
  return a;
 }();
 if(n==10&&m>=1&&m<=200)return to10[size_t(m)];
 static const std::array<Taps,201> to20=[]{
  std::array<Taps,201> a;
  for(int k=1;k<=200;++k)a[size_t(k)]=makeTaps(20,k);
  return a;
 }();
 if(n==20&&m>=1&&m<=200)return to20[size_t(m)];
 thread_local std::map<std::pair<int,int>,Taps> cache;
 auto& t=cache[{n,m}];
 if(t.first.empty()&&n>0&&m>0)t=makeTaps(n,m);
 return t;
}

void resampleViewRgb(const ColourView& image,const Box& b,const Colour& bg,int tw,int th,float* out){
 const int w=b.width(),h=b.height();
 const auto& tx=taps(tw,w);
 const auto& ty=taps(th,h);
 const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
 std::memset(out,0,size_t(tw)*th*3*sizeof(float));
 int cacheY[2]={-1,-1};
 float cacheRow[2][64*3];
 int nextSlot=0;
 const auto getRow=[&](int y)->const float*{
  if(y==cacheY[0])return cacheRow[0];
  if(y==cacheY[1])return cacheRow[1];
  const int slot=nextSlot;nextSlot^=1;
  cacheY[slot]=y;
  float* dst=cacheRow[slot];
  const int iy=b.y0+y;
  if(iy<0||iy>=image.height){
   for(int i=0;i<tw;++i){dst[3*i]=bgr;dst[3*i+1]=bgg;dst[3*i+2]=bgb;}
   return dst;
  }
  const uint8_t* srcRow=image.row(iy);
  const bool fullyInside=(b.x0>=0&&b.x1<image.width);
  for(int i=0;i<tw;++i){
   const int xStart=tx.first[size_t(i)],cnt=tx.count[size_t(i)],off=tx.offset[size_t(i)];
   float sr=0,sg=0,sb=0;
   if(fullyInside){
    const uint8_t* p=srcRow+3*(b.x0+xStart);
    if(cnt==1){
     const float wgt=tx.weight[size_t(off)];
     sr=wgt*p[0];sg=wgt*p[1];sb=wgt*p[2];
    }else{
     for(int c=0;c<cnt;++c){
      const float wgt=tx.weight[size_t(off+c)];
      sr+=wgt*p[3*c];sg+=wgt*p[3*c+1];sb+=wgt*p[3*c+2];
     }
    }
   }else{
    for(int c=0;c<cnt;++c){
     const float wgt=tx.weight[size_t(off+c)];
     const int ix=b.x0+xStart+c;
     if(ix<0||ix>=image.width){sr+=wgt*bgr;sg+=wgt*bgg;sb+=wgt*bgb;}
     else{const uint8_t* p=srcRow+3*ix;sr+=wgt*p[0];sg+=wgt*p[1];sb+=wgt*p[2];}
    }
   }
   dst[3*i]=sr;dst[3*i+1]=sg;dst[3*i+2]=sb;
  }
  return dst;
 };
 const int rowFloats=tw*3;
 for(int j=0;j<th;++j){
  float* o=out+size_t(j)*rowFloats;
  const int yStart=ty.first[size_t(j)],cnt=ty.count[size_t(j)],off=ty.offset[size_t(j)];
  for(int c=0;c<cnt;++c){
   const float wgt=ty.weight[size_t(off+c)];
   const float* row=getRow(yStart+c);
   int i=0;
#if defined(__SSE2__)
   const __m128 vw=_mm_set1_ps(wgt);
   for(;i+4<=rowFloats;i+=4)
    _mm_storeu_ps(o+i,_mm_add_ps(_mm_loadu_ps(o+i),_mm_mul_ps(vw,_mm_loadu_ps(row+i))));
#endif
   for(;i<rowFloats;++i)o[i]+=wgt*row[i];
  }
 }
}

// Pre-composited template view at size dw x dh in row-padded SoA float layout.
// Every row has rowStride = (dw + 7) & ~7 floats with trailing columns zeroed (alpha = 0).
struct CompositedTemplateView {
 float* compR=nullptr;
 float* compG=nullptr;
 float* compB=nullptr;
 float* alpha=nullptr;
 int dw=0,dh=0,rowStride=0;
};

struct CompositedTemplate {
 static constexpr int maxFloats=64*64;
 alignas(32) float compR[maxFloats+8];
 alignas(32) float compG[maxFloats+8];
 alignas(32) float compB[maxFloats+8];
 alignas(32) float alpha[maxFloats+8];
 int dw=0,dh=0,rowStride=0;
 CompositedTemplateView view(){return {compR,compG,compB,alpha,dw,dh,rowStride};}
};

#ifdef PUTGD_EMOJI_X86_SIMD
PUTGD_EMOJI_TARGET_AVX2
void resampleAndCompositeAvx2(const uint8_t* pixels,int s,int dw,int dh,const Colour& bg,CompositedTemplateView& out){
 const int rStride=(dw+7)&~7;
 out.dw=dw;out.dh=dh;out.rowStride=rStride;
 const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
 constexpr float inv255=1.0f/255.0f;
 const __m128 vInv255=_mm_set1_ps(inv255);
 const __m128 vZero=_mm_setzero_ps();
 const __m128 vOne=_mm_set1_ps(1.0f);
 const __m128 vBgr=_mm_set1_ps(bgr),vBgg=_mm_set1_ps(bgg),vBgb=_mm_set1_ps(bgb);

 const auto store4Comp=[&](__m128 p0,__m128 p1,__m128 p2,__m128 p3,int off){
  _MM_TRANSPOSE4_PS(p0,p1,p2,p3);
  const __m128 a=_mm_min_ps(vOne,_mm_max_ps(vZero,_mm_mul_ps(p3,vInv255)));
  const __m128 inv=_mm_sub_ps(vOne,a);
  _mm_storeu_ps(out.compR+off,_mm_add_ps(p0,_mm_mul_ps(inv,vBgr)));
  _mm_storeu_ps(out.compG+off,_mm_add_ps(p1,_mm_mul_ps(inv,vBgg)));
  _mm_storeu_ps(out.compB+off,_mm_add_ps(p2,_mm_mul_ps(inv,vBgb)));
  _mm_storeu_ps(out.alpha+off,a);
 };

 if(dw==s&&dh==s){
  for(int y=0;y<dh;++y){
   const uint8_t* src=pixels+size_t(y)*s*4;
   const int rowBase=y*rStride;
   int i=0;
   for(;i+4<=dw;i+=4){
    const __m128i raw=_mm_loadu_si128(reinterpret_cast<const __m128i*>(src+4*i));
    const __m128 p0=_mm_cvtepi32_ps(_mm_cvtepu8_epi32(raw));
    const __m128 p1=_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(raw,4)));
    const __m128 p2=_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(raw,8)));
    const __m128 p3=_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(raw,12)));
    store4Comp(p0,p1,p2,p3,rowBase+i);
   }
   for(;i<dw;++i){
    const float a=float(src[4*i+3])*inv255,inv=1.0f-a;
    out.compR[rowBase+i]=float(src[4*i])+inv*bgr;
    out.compG[rowBase+i]=float(src[4*i+1])+inv*bgg;
    out.compB[rowBase+i]=float(src[4*i+2])+inv*bgb;
    out.alpha[rowBase+i]=a;
   }
   for(int k=dw;k<rStride;++k){
    out.compR[rowBase+k]=0.f;out.compG[rowBase+k]=0.f;out.compB[rowBase+k]=0.f;out.alpha[rowBase+k]=0.f;
   }
  }
  return;
 }

 // Vertical-first streaming resampler: converts 1 output row at a time into L1-resident
 // vRow[64*4+8] (1 KB) using AVX2 FMA, then runs the horizontal pass directly on float4s.
 const int srcRowFloats=s*4;
 alignas(32) float vRow[64*4+8];
 alignas(32) float hRow[64*4+8];
 const Taps* txPtr=(dw==s)?nullptr:&taps(dw,s);
 const Taps* tyPtr=(dh==s)?nullptr:&taps(dh,s);

 for(int j=0;j<dh;++j){
  if(!tyPtr){
   const uint8_t* src=pixels+size_t(j)*srcRowFloats;
   int f=0;
   for(;f+8<=srcRowFloats;f+=8){
    const __m128i b8=_mm_loadl_epi64(reinterpret_cast<const __m128i*>(src+f));
    _mm256_store_ps(vRow+f,_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(b8)));
   }
   for(;f<srcRowFloats;++f)vRow[f]=float(src[f]);
  }else{
   const auto& ty=*tyPtr;
   const int yStart=ty.first[size_t(j)],cnt=ty.count[size_t(j)],off=ty.offset[size_t(j)];
   const uint8_t* s0=pixels+size_t(yStart)*srcRowFloats;
   if(cnt==2){
    const float w0f=ty.weight[size_t(off)],w1f=ty.weight[size_t(off+1)];
    const __m256 w0=_mm256_set1_ps(w0f),w1=_mm256_set1_ps(w1f);
    const uint8_t* s1=s0+srcRowFloats;
    int f=0;
    for(;f+8<=srcRowFloats;f+=8){
     const __m256 f0=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s0+f))));
     const __m256 f1=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s1+f))));
     _mm256_store_ps(vRow+f,_mm256_fmadd_ps(w1,f1,_mm256_mul_ps(w0,f0)));
    }
    for(;f<srcRowFloats;++f)vRow[f]=w0f*float(s0[f])+w1f*float(s1[f]);
   }else if(cnt==3){
    const float w0f=ty.weight[size_t(off)],w1f=ty.weight[size_t(off+1)],w2f=ty.weight[size_t(off+2)];
    const __m256 w0=_mm256_set1_ps(w0f),w1=_mm256_set1_ps(w1f),w2=_mm256_set1_ps(w2f);
    const uint8_t* s1=s0+srcRowFloats;
    const uint8_t* s2=s1+srcRowFloats;
    int f=0;
    for(;f+8<=srcRowFloats;f+=8){
     const __m256 f0=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s0+f))));
     const __m256 f1=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s1+f))));
     const __m256 f2=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s2+f))));
     _mm256_store_ps(vRow+f,_mm256_fmadd_ps(w2,f2,_mm256_fmadd_ps(w1,f1,_mm256_mul_ps(w0,f0))));
    }
    for(;f<srcRowFloats;++f)vRow[f]=w0f*float(s0[f])+w1f*float(s1[f])+w2f*float(s2[f]);
   }else{
    const __m256 w0=_mm256_set1_ps(ty.weight[size_t(off)]);
    int f=0;
    for(;f+8<=srcRowFloats;f+=8){
     const __m128i b8=_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s0+f));
     _mm256_store_ps(vRow+f,_mm256_mul_ps(w0,_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(b8))));
    }
    for(;f<srcRowFloats;++f)vRow[f]=ty.weight[size_t(off)]*float(s0[f]);
    for(int c=1;c<cnt;++c){
     const float wf=ty.weight[size_t(off+c)];
     const __m256 vw=_mm256_set1_ps(wf);
     const uint8_t* src=pixels+size_t(yStart+c)*srcRowFloats;
     f=0;
     for(;f+8<=srcRowFloats;f+=8){
      const __m128i b8=_mm_loadl_epi64(reinterpret_cast<const __m128i*>(src+f));
      const __m256 vf=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(b8));
      _mm256_store_ps(vRow+f,_mm256_fmadd_ps(vw,vf,_mm256_load_ps(vRow+f)));
     }
     for(;f<srcRowFloats;++f)vRow[f]+=wf*float(src[f]);
    }
   }
  }

  const float* rowOut=vRow;
  if(txPtr){
   const auto& tx=*txPtr;
   for(int i=0;i<dw;++i){
    const int xStart=tx.first[size_t(i)],cnt=tx.count[size_t(i)],off=tx.offset[size_t(i)];
    if(cnt==2){
     __m128 acc=_mm_mul_ps(_mm_load_ps(vRow+4*xStart),_mm_set1_ps(tx.weight[size_t(off)]));
     acc=_mm_fmadd_ps(_mm_load_ps(vRow+4*(xStart+1)),_mm_set1_ps(tx.weight[size_t(off+1)]),acc);
     _mm_store_ps(hRow+4*i,acc);
    }else if(cnt==3){
     __m128 acc=_mm_mul_ps(_mm_load_ps(vRow+4*xStart),_mm_set1_ps(tx.weight[size_t(off)]));
     acc=_mm_fmadd_ps(_mm_load_ps(vRow+4*(xStart+1)),_mm_set1_ps(tx.weight[size_t(off+1)]),acc);
     acc=_mm_fmadd_ps(_mm_load_ps(vRow+4*(xStart+2)),_mm_set1_ps(tx.weight[size_t(off+2)]),acc);
     _mm_store_ps(hRow+4*i,acc);
    }else{
     __m128 acc=_mm_setzero_ps();
     for(int c=0;c<cnt;++c)
      acc=_mm_fmadd_ps(_mm_load_ps(vRow+4*(xStart+c)),_mm_set1_ps(tx.weight[size_t(off+c)]),acc);
     _mm_store_ps(hRow+4*i,acc);
    }
   }
   rowOut=hRow;
  }

  const int rowBase=j*rStride;
  int i=0;
  for(;i+4<=dw;i+=4)
   store4Comp(_mm_load_ps(rowOut+4*i),_mm_load_ps(rowOut+4*(i+1)),_mm_load_ps(rowOut+4*(i+2)),_mm_load_ps(rowOut+4*(i+3)),rowBase+i);
  for(;i<dw;++i){
   const float a=std::clamp(rowOut[4*i+3]*inv255,0.0f,1.0f),inv=1.0f-a;
   out.compR[rowBase+i]=rowOut[4*i]+inv*bgr;
   out.compG[rowBase+i]=rowOut[4*i+1]+inv*bgg;
   out.compB[rowBase+i]=rowOut[4*i+2]+inv*bgb;
   out.alpha[rowBase+i]=a;
  }
  for(int k=dw;k<rStride;++k){
   out.compR[rowBase+k]=0.f;out.compG[rowBase+k]=0.f;out.compB[rowBase+k]=0.f;out.alpha[rowBase+k]=0.f;
  }
 }
}
#endif

void resampleAndCompositeSse2(const uint8_t* pixels,int s,int dw,int dh,const Colour& bg,CompositedTemplateView& out){
 const int rStride=(dw+7)&~7;
 out.dw=dw;out.dh=dh;out.rowStride=rStride;
 const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
 constexpr float inv255=1.0f/255.0f;
 if(dw==s&&dh==s){
  for(int y=0;y<dh;++y){
   const uint8_t* src=pixels+size_t(y)*s*4;
   const int rowBase=y*rStride;
   for(int i=0;i<dw;++i){
    const float a=float(src[4*i+3])*inv255,inv=1.0f-a;
    out.compR[rowBase+i]=float(src[4*i])+inv*bgr;
    out.compG[rowBase+i]=float(src[4*i+1])+inv*bgg;
    out.compB[rowBase+i]=float(src[4*i+2])+inv*bgb;
    out.alpha[rowBase+i]=a;
   }
   for(int k=dw;k<rStride;++k){
    out.compR[rowBase+k]=0.f;out.compG[rowBase+k]=0.f;out.compB[rowBase+k]=0.f;out.alpha[rowBase+k]=0.f;
   }
  }
  return;
 }
 const auto& tx=taps(dw,s);
 const auto& ty=taps(dh,s);
 const int srcRowFloats=s*4;
 alignas(16) float vRow[64*4+4];
 for(int j=0;j<dh;++j){
  const int yStart=ty.first[size_t(j)],cnt=ty.count[size_t(j)],off=ty.offset[size_t(j)];
  std::memset(vRow,0,size_t(srcRowFloats)*sizeof(float));
  for(int c=0;c<cnt;++c){
   const float wf=ty.weight[size_t(off+c)];
   const uint8_t* src=pixels+size_t(yStart+c)*srcRowFloats;
   for(int f=0;f<srcRowFloats;++f)vRow[f]+=wf*float(src[f]);
  }
  const int rowBase=j*rStride;
  for(int i=0;i<dw;++i){
   const int xStart=tx.first[size_t(i)],xcnt=tx.count[size_t(i)],xoff=tx.offset[size_t(i)];
   float r=0,g=0,b=0,a=0;
   for(int c=0;c<xcnt;++c){
    const float wgt=tx.weight[size_t(xoff+c)];
    const float* p=vRow+4*(xStart+c);
    r+=wgt*p[0];g+=wgt*p[1];b+=wgt*p[2];a+=wgt*p[3];
   }
   const float af=std::clamp(a*inv255,0.0f,1.0f),inv=1.0f-af;
   out.compR[rowBase+i]=r+inv*bgr;
   out.compG[rowBase+i]=g+inv*bgg;
   out.compB[rowBase+i]=b+inv*bgb;
   out.alpha[rowBase+i]=af;
  }
  for(int k=dw;k<rStride;++k){
   out.compR[rowBase+k]=0.f;out.compG[rowBase+k]=0.f;out.compB[rowBase+k]=0.f;out.alpha[rowBase+k]=0.f;
  }
 }
}

// Continuous 2D summed-area table over an in-bounds image region U for O(dw*dh)
// exact area-averaged resampling of any scale < 1 sub-box inside U.
// Packed {R, G, B, 0} uint32_t per pixel so AVX2 processes all 3 channels in one __m256d.
struct IntegralPatch {
 struct SatPx { uint32_t v[4]; };
 Box area;
 int stride=0;
 bool valid=false;
 Buffer<SatPx> sat;
 void build(const ColourView& image,const Box& u){
  valid=false;
  const int x0=std::max(0,u.x0),y0=std::max(0,u.y0);
  const int x1=std::min(image.width-1,u.x1),y1=std::min(image.height-1,u.y1);
  if(x0>x1||y0>y1)return;
  const int uw=x1-x0+1,uh=y1-y0+1;
  if(qint64(uw)*uh>256*256)return;
  area={x0,y0,x1,y1};
  stride=uw+1;
  const size_t total=size_t(uh+1)*size_t(stride);
  sat.resize(total);
  std::memset(sat.data(),0,size_t(stride)*sizeof(SatPx));
  for(int y=0;y<uh;++y){
   const uint8_t* src=image.row(y0+y)+3*x0;
   const SatPx* prev=sat.data()+size_t(y)*stride;
   SatPx* cur=sat.data()+size_t(y+1)*stride;
   cur[0]={{0,0,0,0}};
   uint32_t sr=0,sg=0,sb=0;
   for(int x=0;x<uw;++x){
    sr+=src[3*x];sg+=src[3*x+1];sb+=src[3*x+2];
    cur[x+1]={{prev[x+1].v[0]+sr,prev[x+1].v[1]+sg,prev[x+1].v[2]+sb,0}};
   }
  }
  valid=true;
 }
 bool contains(const Box& box)const{
  return valid&&box.x0>=area.x0&&box.x1<=area.x1&&box.y0>=area.y0&&box.y1<=area.y1;
 }
#ifdef PUTGD_EMOJI_X86_SIMD
 PUTGD_EMOJI_TARGET_AVX2
 void evalSatRowAvx2(int yk,double yf,const int* kx,const double* fx,int dw,double* dst)const{
  const SatPx* row0=sat.data()+size_t(yk)*stride;
  if(yf==0.0){
   for(int i=0;i<=dw;++i){
    const int xk=kx[i];
    const __m128i i00=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row0[xk]));
    const __m128i i01=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row0[xk+1]));
    _mm256_store_pd(dst+4*i,_mm256_fmadd_pd(_mm256_set1_pd(fx[i]),_mm256_cvtepi32_pd(_mm_sub_epi32(i01,i00)),_mm256_cvtepi32_pd(i00)));
   }
  }else{
   const __m256d vfy=_mm256_set1_pd(yf);
   const SatPx* row1=row0+stride;
   for(int i=0;i<=dw;++i){
    const int xk=kx[i];
    const __m256d vfx=_mm256_set1_pd(fx[i]);
    const __m128i i00=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row0[xk]));
    const __m128i i01=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row0[xk+1]));
    const __m128i i10=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row1[xk]));
    const __m128i i11=_mm_loadu_si128(reinterpret_cast<const __m128i*>(&row1[xk+1]));
    const __m256d top=_mm256_fmadd_pd(vfx,_mm256_cvtepi32_pd(_mm_sub_epi32(i01,i00)),_mm256_cvtepi32_pd(i00));
    const __m256d bot=_mm256_fmadd_pd(vfx,_mm256_cvtepi32_pd(_mm_sub_epi32(i11,i10)),_mm256_cvtepi32_pd(i10));
    _mm256_store_pd(dst+4*i,_mm256_fmadd_pd(vfy,_mm256_sub_pd(bot,top),top));
   }
  }
 }

 PUTGD_EMOJI_TARGET_AVX2
 void resampleToRowPaddedSoaAvx2(const Box& box,const Colour& bg,int dw,int dh,int rStride,float* hR,float* hG,float* hB,float* minW)const{
  const int w=box.width(),h=box.height();
  const int uw=area.width(),uh=area.height();
  const int ox=box.x0-area.x0,oy=box.y0-area.y0;
  int kx[65],ky[65];
  double fx[65],fy[65];
  for(int i=0;i<=dw;++i){
   const double x=double(ox)+double(i)*w/dw;
   const int k=std::min(uw-1,int(x));
   kx[i]=k;fx[i]=x-k;
  }
  for(int j=0;j<=dh;++j){
   const double y=double(oy)+double(j)*h/dh;
   const int k=std::min(uh-1,int(y));
   ky[j]=k;fy[j]=y-k;
  }
  // Stream 2 rows (4 KB, L1 resident) instead of a full 65x65x4 (135 KB) grid.
  alignas(32) double rowBuf[2][65*4];
  const __m256d vInvArea=_mm256_set1_pd(double(dw*dh)/(double(w)*h));
  const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
  constexpr float inkThresh=0.1f*255.0f;
  const __m128 vBgr=_mm_set1_ps(bgr),vBgg=_mm_set1_ps(bgg),vBgb=_mm_set1_ps(bgb);
  const __m128 vInkT=_mm_set1_ps(inkThresh);
  const __m128 vAbs=_mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
  const __m128 vOne=_mm_set1_ps(1.0f);

  evalSatRowAvx2(ky[0],fy[0],kx,fx,dw,rowBuf[0]);
  for(int j=0;j<dh;++j){
   const double* gA=rowBuf[j&1];
   double* gB=rowBuf[(j+1)&1];
   evalSatRowAvx2(ky[j+1],fy[j+1],kx,fx,dw,gB);
   const int rowBase=j*rStride;
   __m256d prev=_mm256_sub_pd(_mm256_load_pd(gB),_mm256_load_pd(gA));
   int i=0;
   for(;i+4<=dw;i+=4){
    const __m256d c1=_mm256_sub_pd(_mm256_load_pd(gB+4*(i+1)),_mm256_load_pd(gA+4*(i+1)));
    const __m256d c2=_mm256_sub_pd(_mm256_load_pd(gB+4*(i+2)),_mm256_load_pd(gA+4*(i+2)));
    const __m256d c3=_mm256_sub_pd(_mm256_load_pd(gB+4*(i+3)),_mm256_load_pd(gA+4*(i+3)));
    const __m256d c4=_mm256_sub_pd(_mm256_load_pd(gB+4*(i+4)),_mm256_load_pd(gA+4*(i+4)));
    __m128 p0=_mm256_cvtpd_ps(_mm256_mul_pd(_mm256_sub_pd(c1,prev),vInvArea));
    __m128 p1=_mm256_cvtpd_ps(_mm256_mul_pd(_mm256_sub_pd(c2,c1),vInvArea));
    __m128 p2=_mm256_cvtpd_ps(_mm256_mul_pd(_mm256_sub_pd(c3,c2),vInvArea));
    __m128 p3=_mm256_cvtpd_ps(_mm256_mul_pd(_mm256_sub_pd(c4,c3),vInvArea));
    prev=c4;
    _MM_TRANSPOSE4_PS(p0,p1,p2,p3);
    _mm_storeu_ps(hR+rowBase+i,p0);
    _mm_storeu_ps(hG+rowBase+i,p1);
    _mm_storeu_ps(hB+rowBase+i,p2);
    const __m128 mR=_mm_cmpgt_ps(_mm_and_ps(_mm_sub_ps(p0,vBgr),vAbs),vInkT);
    const __m128 mG=_mm_cmpgt_ps(_mm_and_ps(_mm_sub_ps(p1,vBgg),vAbs),vInkT);
    const __m128 mB=_mm_cmpgt_ps(_mm_and_ps(_mm_sub_ps(p2,vBgb),vAbs),vInkT);
    _mm_storeu_ps(minW+rowBase+i,_mm_and_ps(_mm_or_ps(_mm_or_ps(mR,mG),mB),vOne));
   }
   for(;i<dw;++i){
    const __m256d cur=_mm256_sub_pd(_mm256_load_pd(gB+4*(i+1)),_mm256_load_pd(gA+4*(i+1)));
    const __m128 f=_mm256_cvtpd_ps(_mm256_mul_pd(_mm256_sub_pd(cur,prev),vInvArea));
    prev=cur;
    alignas(16) float rgb[4];
    _mm_store_ps(rgb,f);
    hR[rowBase+i]=rgb[0];hG[rowBase+i]=rgb[1];hB[rowBase+i]=rgb[2];
    const bool inked=std::abs(rgb[0]-bgr)>inkThresh||std::abs(rgb[1]-bgg)>inkThresh||std::abs(rgb[2]-bgb)>inkThresh;
    minW[rowBase+i]=inked?1.0f:0.0f;
   }
   for(int k=dw;k<rStride;++k){
    hR[rowBase+k]=0.f;hG[rowBase+k]=0.f;hB[rowBase+k]=0.f;minW[rowBase+k]=0.f;
   }
  }
 }
#endif
 void resampleToRowPaddedSoaScalar(const Box& box,const Colour& bg,int dw,int dh,int rStride,float* hR,float* hG,float* hB,float* minW)const{
  const int w=box.width(),h=box.height();
  const int uw=area.width(),uh=area.height();
  const int ox=box.x0-area.x0,oy=box.y0-area.y0;
  int kx[65],ky[65];
  double fx[65],fy[65];
  for(int i=0;i<=dw;++i){
   const double x=double(ox)+double(i)*w/dw;
   const int k=std::min(uw-1,int(x));
   kx[i]=k;fx[i]=x-k;
  }
  for(int j=0;j<=dh;++j){
   const double y=double(oy)+double(j)*h/dh;
   const int k=std::min(uh-1,int(y));
   ky[j]=k;fy[j]=y-k;
  }
  double grid[65*65*4];
  const int gw=dw+1;
  for(int j=0;j<=dh;++j){
   const int yk=ky[j];const double yf=fy[j];
   const SatPx* row0=sat.data()+size_t(yk)*stride;
   const SatPx* row1=row0+stride;
   double* oRow=grid+size_t(j)*gw*4;
   for(int i=0;i<=dw;++i){
    const int xk=kx[i];const double xf=fx[i];
    for(int c=0;c<3;++c){
     const double top=double(row0[xk].v[c])+xf*(double(row0[xk+1].v[c])-double(row0[xk].v[c]));
     const double bot=double(row1[xk].v[c])+xf*(double(row1[xk+1].v[c])-double(row1[xk].v[c]));
     oRow[4*i+c]=top+yf*(bot-top);
    }
   }
  }
  const double invArea=double(dw*dh)/(double(w)*h);
  const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
  constexpr float inkThresh=0.1f*255.0f;
  for(int j=0;j<dh;++j){
   const double* gA=grid+size_t(j)*gw*4;
   const double* gB=gA+size_t(gw)*4;
   const int rowBase=j*rStride;
   for(int i=0;i<dw;++i){
    const float rv=float(((gB[4*(i+1)]-gB[4*i])-(gA[4*(i+1)]-gA[4*i]))*invArea);
    const float gv=float(((gB[4*(i+1)+1]-gB[4*i+1])-(gA[4*(i+1)+1]-gA[4*i+1]))*invArea);
    const float bv=float(((gB[4*(i+1)+2]-gB[4*i+2])-(gA[4*(i+1)+2]-gA[4*i+2]))*invArea);
    hR[rowBase+i]=rv;hG[rowBase+i]=gv;hB[rowBase+i]=bv;
    const bool inked=std::abs(rv-bgr)>inkThresh||std::abs(gv-bgg)>inkThresh||std::abs(bv-bgb)>inkThresh;
    minW[rowBase+i]=inked?1.0f:0.0f;
   }
   for(int k=dw;k<rStride;++k){
    hR[rowBase+k]=0.f;hG[rowBase+k]=0.f;hB[rowBase+k]=0.f;minW[rowBase+k]=0.f;
   }
  }
 }
};

struct DirectPatch {
 Box area;
 int stride=0;
 bool valid=false;
 Buffer<float> r,g,b,minW;
 void build(const ColourView& image,const Box& u,const Colour& bg){
  valid=false;
  const int uw=u.width(),uh=u.height();
  if(uw<=0||uh<=0||qint64(uw)*uh>128*128)return;
  area=u;
  stride=(uw+7)&~7;
  const size_t total=size_t(uh)*size_t(stride)+8;
  r.resize(total);g.resize(total);b.resize(total);minW.resize(total);
  const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
  constexpr float inkThresh=0.1f*255.0f;
  for(int y=0;y<uh;++y){
   const int iy=u.y0+y;
   const bool yIn=(iy>=0&&iy<image.height);
   const uint8_t* row=yIn?image.row(iy):nullptr;
   float* dR=r.data()+size_t(y)*stride;
   float* dG=g.data()+size_t(y)*stride;
   float* dB=b.data()+size_t(y)*stride;
   float* dW=minW.data()+size_t(y)*stride;
   for(int x=0;x<uw;++x){
    const int ix=u.x0+x;
    float rv,gv,bv;
    if(yIn&&ix>=0&&ix<image.width){
     const uint8_t* q=row+3*ix;rv=float(q[0]);gv=float(q[1]);bv=float(q[2]);
    }else{
     rv=bgr;gv=bgg;bv=bgb;
    }
    dR[x]=rv;dG[x]=gv;dB[x]=bv;
    const bool inked=std::abs(rv-bgr)>inkThresh||std::abs(gv-bgg)>inkThresh||std::abs(bv-bgb)>inkThresh;
    dW[x]=inked?1.0f:0.0f;
   }
  }
  valid=true;
 }
 bool contains(const Box& box)const{
  return valid&&box.x0>=area.x0&&box.x1<=area.x1&&box.y0>=area.y0&&box.y1<=area.y1;
 }
};

struct PreparedBox {
 Box box;
 int dw=0,dh=0,totalFloats=0;
 int offset=0;
};

// Score a row-padded CompositedTemplateView against a row-padded flat PreparedBox (multiple of 8 floats, zero-padded).
inline double nativeScoreFlatSse2(const CompositedTemplateView& ct,const float* hR,const float* hG,const float* hB,const float* minW,int totalFloats,double limit){
 const int activePixels=ct.dw*ct.dh;
 const double maxSumScale=(limit+1e-4)*3.0*255.0;
 const int mid=(totalFloats/2)&~3;
#if defined(__SSE2__)
 const __m128 absMask=_mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
 __m128 vSum=_mm_setzero_ps(),vWgt=_mm_setzero_ps();
 int i=0;
 for(;i+4<=mid;i+=4){
  const __m128 dr=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compR+i),_mm_loadu_ps(hR+i)),absMask);
  const __m128 dg=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compG+i),_mm_loadu_ps(hG+i)),absMask);
  const __m128 db=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compB+i),_mm_loadu_ps(hB+i)),absMask);
  const __m128 diff=_mm_add_ps(_mm_add_ps(dr,dg),db);
  const __m128 w=_mm_max_ps(_mm_loadu_ps(ct.alpha+i),_mm_loadu_ps(minW+i));
  vSum=_mm_add_ps(vSum,_mm_mul_ps(w,diff));
  vWgt=_mm_add_ps(vWgt,w);
 }
 if(limit<8.0&&i>0){
  alignas(16) float s4[4],w4[4];
  _mm_store_ps(s4,vSum);_mm_store_ps(w4,vWgt);
  const double curSum=double(s4[0])+s4[1]+s4[2]+s4[3];
  const double curWgt=double(w4[0])+w4[1]+w4[2]+w4[3];
  const int doneRows=i/ct.rowStride;
  if(curSum>maxSumScale*(curWgt+double(activePixels-doneRows*ct.dw)))return 9.0;
 }
 for(;i+4<=totalFloats;i+=4){
  const __m128 dr=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compR+i),_mm_loadu_ps(hR+i)),absMask);
  const __m128 dg=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compG+i),_mm_loadu_ps(hG+i)),absMask);
  const __m128 db=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compB+i),_mm_loadu_ps(hB+i)),absMask);
  const __m128 diff=_mm_add_ps(_mm_add_ps(dr,dg),db);
  const __m128 w=_mm_max_ps(_mm_loadu_ps(ct.alpha+i),_mm_loadu_ps(minW+i));
  vSum=_mm_add_ps(vSum,_mm_mul_ps(w,diff));
  vWgt=_mm_add_ps(vWgt,w);
 }
 alignas(16) float s4[4],w4[4];
 _mm_store_ps(s4,vSum);_mm_store_ps(w4,vWgt);
 const double sum=double(s4[0])+s4[1]+s4[2]+s4[3];
 const double weights=double(w4[0])+w4[1]+w4[2]+w4[3];
#else
 double sum=0,weights=0;
 for(int i=0;i<totalFloats;++i){
  const double diff=std::abs(double(ct.compR[i])-hR[i])+std::abs(double(ct.compG[i])-hG[i])+std::abs(double(ct.compB[i])-hB[i]);
  const double w=std::max(double(ct.alpha[i]),double(minW[i]));
  sum+=w*diff;weights+=w;
 }
#endif
 return weights>0?sum/(weights*3.0*255.0):9.0;
}

inline double nativeScorePatchSse2(const CompositedTemplateView& ct,const DirectPatch& patch,const Box& b,double limit){
 const int dw=ct.dw,dh=ct.dh,rStride=ct.rowStride,n=dw*dh,st=patch.stride;
 const int ox=b.x0-patch.area.x0,oy=b.y0-patch.area.y0;
 const double maxSumScale=(limit+1e-4)*3.0*255.0;
 const int midY=dh/2;
#if defined(__SSE2__)
 const __m128 absMask=_mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
 __m128 vSum=_mm_setzero_ps(),vWgt=_mm_setzero_ps();
#endif
 double tailSum=0,tailWgt=0;
 for(int y=0;y<dh;++y){
  if(y==midY&&limit<8.0&&y>0){
   double curSum=tailSum,curWgt=tailWgt;
#if defined(__SSE2__)
   alignas(16) float s4[4],w4[4];
   _mm_store_ps(s4,vSum);_mm_store_ps(w4,vWgt);
   curSum+=double(s4[0])+s4[1]+s4[2]+s4[3];
   curWgt+=double(w4[0])+w4[1]+w4[2]+w4[3];
#endif
   if(curSum>maxSumScale*(curWgt+double(n-y*dw)))return 9.0;
  }
  const size_t pOff=size_t(oy+y)*st+size_t(ox);
  const float* hR=patch.r.data()+pOff;
  const float* hG=patch.g.data()+pOff;
  const float* hB=patch.b.data()+pOff;
  const float* minW=patch.minW.data()+pOff;
  const int cOff=y*rStride;
  int x=0;
#if defined(__SSE2__)
  for(;x+4<=dw;x+=4){
   const __m128 dr=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compR+cOff+x),_mm_loadu_ps(hR+x)),absMask);
   const __m128 dg=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compG+cOff+x),_mm_loadu_ps(hG+x)),absMask);
   const __m128 db=_mm_and_ps(_mm_sub_ps(_mm_loadu_ps(ct.compB+cOff+x),_mm_loadu_ps(hB+x)),absMask);
   const __m128 diff=_mm_add_ps(_mm_add_ps(dr,dg),db);
   const __m128 w=_mm_max_ps(_mm_loadu_ps(ct.alpha+cOff+x),_mm_loadu_ps(minW+x));
   vSum=_mm_add_ps(vSum,_mm_mul_ps(w,diff));
   vWgt=_mm_add_ps(vWgt,w);
  }
#endif
  for(;x<dw;++x){
   const double diff=std::abs(double(ct.compR[cOff+x])-hR[x])+std::abs(double(ct.compG[cOff+x])-hG[x])+std::abs(double(ct.compB[cOff+x])-hB[x]);
   const double w=std::max(double(ct.alpha[cOff+x]),double(minW[x]));
   tailSum+=w*diff;tailWgt+=w;
  }
 }
 double sum=tailSum,weights=tailWgt;
#if defined(__SSE2__)
 alignas(16) float s4[4],w4[4];
 _mm_store_ps(s4,vSum);_mm_store_ps(w4,vWgt);
 sum+=double(s4[0])+s4[1]+s4[2]+s4[3];
 weights+=double(w4[0])+w4[1]+w4[2]+w4[3];
#endif
 return weights>0?sum/(weights*3.0*255.0):9.0;
}

#ifdef PUTGD_EMOJI_X86_SIMD
PUTGD_EMOJI_TARGET_AVX2
double nativeScoreFlatAvx2(const CompositedTemplateView& ct,const float* hR,const float* hG,const float* hB,const float* minW,int totalFloats,double limit){
 const int activePixels=ct.dw*ct.dh;
 const double maxSumScale=(limit+1e-4)*3.0*255.0;
 const int mid=(totalFloats/2)&~7;
 const __m256 absMask=_mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
 __m256 vSum=_mm256_setzero_ps(),vWgt=_mm256_setzero_ps();
 int i=0;
 for(;i<mid;i+=8){
  const __m256 dr=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compR+i),_mm256_loadu_ps(hR+i)),absMask);
  const __m256 dg=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compG+i),_mm256_loadu_ps(hG+i)),absMask);
  const __m256 db=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compB+i),_mm256_loadu_ps(hB+i)),absMask);
  const __m256 diff=_mm256_add_ps(_mm256_add_ps(dr,dg),db);
  const __m256 w=_mm256_max_ps(_mm256_loadu_ps(ct.alpha+i),_mm256_loadu_ps(minW+i));
  vSum=_mm256_fmadd_ps(w,diff,vSum);
  vWgt=_mm256_add_ps(vWgt,w);
 }
 if(limit<8.0&&i>0){
  alignas(32) float s8[8],w8[8];
  _mm256_store_ps(s8,vSum);_mm256_store_ps(w8,vWgt);
  const double curSum=(double(s8[0])+s8[1]+s8[2]+s8[3])+(double(s8[4])+s8[5]+s8[6]+s8[7]);
  const double curWgt=(double(w8[0])+w8[1]+w8[2]+w8[3])+(double(w8[4])+w8[5]+w8[6]+w8[7]);
  const int doneRows=i/ct.rowStride;
  if(curSum>maxSumScale*(curWgt+double(activePixels-doneRows*ct.dw)))return 9.0;
 }
 for(;i<totalFloats;i+=8){
  const __m256 dr=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compR+i),_mm256_loadu_ps(hR+i)),absMask);
  const __m256 dg=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compG+i),_mm256_loadu_ps(hG+i)),absMask);
  const __m256 db=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compB+i),_mm256_loadu_ps(hB+i)),absMask);
  const __m256 diff=_mm256_add_ps(_mm256_add_ps(dr,dg),db);
  const __m256 w=_mm256_max_ps(_mm256_loadu_ps(ct.alpha+i),_mm256_loadu_ps(minW+i));
  vSum=_mm256_fmadd_ps(w,diff,vSum);
  vWgt=_mm256_add_ps(vWgt,w);
 }
 alignas(32) float s8[8],w8[8];
 _mm256_store_ps(s8,vSum);_mm256_store_ps(w8,vWgt);
 const double sum=(double(s8[0])+s8[1]+s8[2]+s8[3])+(double(s8[4])+s8[5]+s8[6]+s8[7]);
 const double weights=(double(w8[0])+w8[1]+w8[2]+w8[3])+(double(w8[4])+w8[5]+w8[6]+w8[7]);
 return weights>0?sum/(weights*3.0*255.0):9.0;
}

// Pure-AVX2 row-masked patch scorer: zero SSE2 fallback, zero scalar tail.
PUTGD_EMOJI_TARGET_AVX2
double nativeScorePatchAvx2(const CompositedTemplateView& ct,const DirectPatch& patch,const Box& b,double limit){
 const int dw=ct.dw,dh=ct.dh,rStride=ct.rowStride,n=dw*dh,st=patch.stride;
 const int ox=b.x0-patch.area.x0,oy=b.y0-patch.area.y0;
 const double maxSumScale=(limit+1e-4)*3.0*255.0;
 const int midY=dh/2;
 const __m256 abs256=_mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
 const int fullEnd=dw&~7;
 const int rem=dw&7;
 const __m256 tailMask=_mm256_castsi256_ps(_mm256_setr_epi32(
  rem>0?-1:0,rem>1?-1:0,rem>2?-1:0,rem>3?-1:0,rem>4?-1:0,rem>5?-1:0,rem>6?-1:0,0));
 __m256 vSum=_mm256_setzero_ps(),vWgt=_mm256_setzero_ps();
 for(int y=0;y<dh;++y){
  if(y==midY&&limit<8.0&&y>0){
   alignas(32) float a8[8],b8[8];
   _mm256_store_ps(a8,vSum);_mm256_store_ps(b8,vWgt);
   const double curSum=(double(a8[0])+a8[1]+a8[2]+a8[3])+(double(a8[4])+a8[5]+a8[6]+a8[7]);
   const double curWgt=(double(b8[0])+b8[1]+b8[2]+b8[3])+(double(b8[4])+b8[5]+b8[6]+b8[7]);
   if(curSum>maxSumScale*(curWgt+double(n-y*dw)))return 9.0;
  }
  const size_t pOff=size_t(oy+y)*st+size_t(ox);
  const float* hR=patch.r.data()+pOff;
  const float* hG=patch.g.data()+pOff;
  const float* hB=patch.b.data()+pOff;
  const float* minW=patch.minW.data()+pOff;
  const int cOff=y*rStride;
  for(int x=0;x<fullEnd;x+=8){
   const __m256 dr=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compR+cOff+x),_mm256_loadu_ps(hR+x)),abs256);
   const __m256 dg=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compG+cOff+x),_mm256_loadu_ps(hG+x)),abs256);
   const __m256 db=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compB+cOff+x),_mm256_loadu_ps(hB+x)),abs256);
   const __m256 diff=_mm256_add_ps(_mm256_add_ps(dr,dg),db);
   const __m256 w=_mm256_max_ps(_mm256_loadu_ps(ct.alpha+cOff+x),_mm256_loadu_ps(minW+x));
   vSum=_mm256_fmadd_ps(w,diff,vSum);
   vWgt=_mm256_add_ps(vWgt,w);
  }
  if(rem){
   const int x=fullEnd;
   const __m256 dr=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compR+cOff+x),_mm256_loadu_ps(hR+x)),abs256);
   const __m256 dg=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compG+cOff+x),_mm256_loadu_ps(hG+x)),abs256);
   const __m256 db=_mm256_and_ps(_mm256_sub_ps(_mm256_loadu_ps(ct.compB+cOff+x),_mm256_loadu_ps(hB+x)),abs256);
   const __m256 diff=_mm256_add_ps(_mm256_add_ps(dr,dg),db);
   const __m256 w=_mm256_and_ps(_mm256_max_ps(_mm256_loadu_ps(ct.alpha+cOff+x),_mm256_loadu_ps(minW+x)),tailMask);
   vSum=_mm256_fmadd_ps(w,diff,vSum);
   vWgt=_mm256_add_ps(vWgt,w);
  }
 }
 alignas(32) float a8[8],b8[8];
 _mm256_store_ps(a8,vSum);_mm256_store_ps(b8,vWgt);
 const double sum=(double(a8[0])+a8[1]+a8[2]+a8[3])+(double(a8[4])+a8[5]+a8[6]+a8[7]);
 const double weights=(double(b8[0])+b8[1]+b8[2]+b8[3])+(double(b8[4])+b8[5]+b8[6]+b8[7]);
 return weights>0?sum/(weights*3.0*255.0):9.0;
}
#endif

using HeapPair=std::pair<int,int>;
inline void heapTake(std::vector<HeapPair>& heap,int sum,int t,int keep){
 const HeapPair entry{sum,t};
 if(int(heap.size())<keep){
  heap.push_back(entry);
  std::push_heap(heap.begin(),heap.end());
 }else if(entry<heap.front()){
  std::pop_heap(heap.begin(),heap.end());
  heap.back()=entry;
  std::push_heap(heap.begin(),heap.end());
 }
}

constexpr int coarseBatchMax=8;
struct CoarseQuery {
 uint8_t sum80[summary5x5Stride];
 uint8_t rgb[64*64*3+32];
 double queryShare=0.0;
 float loShare=0.f,hiShare=0.f;
 int lo=0,hi=0;
 int inRangeCount=0;
 int capLimit=INT_MAX;
 int sadLimit=INT_MAX;
 std::vector<HeapPair>* heap=nullptr;
};

// Exact std::lround((255 - a) * bg / 255.0) lookup table for compositing template pixels.
struct UnderTable {
 alignas(16) uint32_t rgba[256];
 uint8_t ch[3][256];
 static UnderTable of(const Colour& bg){
  UnderTable t;
  for(int a=0;a<256;++a){
   const uint32_t r=uint32_t(std::clamp(std::lround((255-a)*bg.r/255.0),0L,255L));
   const uint32_t g=uint32_t(std::clamp(std::lround((255-a)*bg.g/255.0),0L,255L));
   const uint32_t b=uint32_t(std::clamp(std::lround((255-a)*bg.b/255.0),0L,255L));
   t.ch[0][a]=uint8_t(r);t.ch[1][a]=uint8_t(g);t.ch[2][a]=uint8_t(b);
   t.rgba[a]=r|(g<<8)|(b<<16);
  }
  return t;
 }
};

#ifdef PUTGD_EMOJI_X86_SIMD
PUTGD_EMOJI_TARGET_AVX2
int fullDiffAvx2(const uint8_t* p,const uint8_t* big4,int fn,const UnderTable& under,int bound){
 const __m256i vRgbMask=_mm256_setr_epi16(-1,-1,-1,0,-1,-1,-1,0,-1,-1,-1,0,-1,-1,-1,0);
 const __m256i vOnes=_mm256_set1_epi16(1);
 __m256i acc32=_mm256_setzero_si256();
 int sum=0,i=0;
 const int fn8=fn&~7;
 while(i<fn8){
  const int chunkEnd=std::min(fn8,i+64);
  __m256i acc16_0=_mm256_setzero_si256(),acc16_1=_mm256_setzero_si256();
  for(;i<chunkEnd;i+=8){
   const __m256i px0=_mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+4*i)));
   const __m256i bg0=_mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(big4+4*i)));
   const __m256i u0=_mm256_cvtepu8_epi16(_mm_setr_epi32(
    int(under.rgba[p[4*i+3]]),int(under.rgba[p[4*i+7]]),int(under.rgba[p[4*i+11]]),int(under.rgba[p[4*i+15]])));
   const __m256i d0=_mm256_and_si256(_mm256_abs_epi16(_mm256_sub_epi16(_mm256_add_epi16(px0,u0),bg0)),vRgbMask);
   acc16_0=_mm256_add_epi16(acc16_0,d0);

   const __m256i px1=_mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+4*(i+4))));
   const __m256i bg1=_mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(big4+4*(i+4))));
   const __m256i u1=_mm256_cvtepu8_epi16(_mm_setr_epi32(
    int(under.rgba[p[4*(i+4)+3]]),int(under.rgba[p[4*(i+4)+7]]),int(under.rgba[p[4*(i+4)+11]]),int(under.rgba[p[4*(i+4)+15]])));
   const __m256i d1=_mm256_and_si256(_mm256_abs_epi16(_mm256_sub_epi16(_mm256_add_epi16(px1,u1),bg1)),vRgbMask);
   acc16_1=_mm256_add_epi16(acc16_1,d1);
  }
  acc32=_mm256_add_epi32(acc32,_mm256_madd_epi16(_mm256_add_epi16(acc16_0,acc16_1),vOnes));
  if(bound<INT_MAX||i==fn8){
   const __m128i lo=_mm256_castsi256_si128(acc32),hi=_mm256_extracti128_si256(acc32,1);
   const __m128i s4=_mm_add_epi32(lo,hi);
   const __m128i s2=_mm_add_epi32(s4,_mm_shuffle_epi32(s4,0x4E));
   const __m128i s1=_mm_add_epi32(s2,_mm_shuffle_epi32(s2,0xB1));
   sum=_mm_cvtsi128_si32(s1);
   if(sum>=bound)return sum;
  }
 }
 for(;i<fn&&sum<bound;++i){
  const int a=p[4*i+3];
  for(int c=0;c<3;++c)sum+=std::abs(int(p[4*i+c])+int(under.ch[c][a])-int(big4[4*i+c]));
 }
 return sum;
}

PUTGD_EMOJI_TARGET_AVX2
inline int sad80Avx2(const __m256i t0,const __m256i t1,const __m128i t2,const __m256i q0,const __m256i q1,const __m128i q2){
 const __m256i s256=_mm256_add_epi64(_mm256_sad_epu8(t0,q0),_mm256_sad_epu8(t1,q1));
 const __m128i s128=_mm_add_epi64(_mm_add_epi64(_mm256_castsi256_si128(s256),_mm256_extracti128_si256(s256,1)),_mm_sad_epu8(t2,q2));
 return _mm_cvtsi128_si32(s128)+_mm_cvtsi128_si32(_mm_unpackhi_epi64(s128,s128));
}

PUTGD_EMOJI_TARGET_AVX2
inline __m128i sad80VecAvx2(const __m256i t0,const __m256i t1,const __m128i t2,const __m256i q0,const __m256i q1,const __m128i q2){
 const __m256i s256=_mm256_add_epi64(_mm256_sad_epu8(t0,q0),_mm256_sad_epu8(t1,q1));
 return _mm_add_epi64(_mm_add_epi64(_mm256_castsi256_si128(s256),_mm256_extracti128_si256(s256,1)),_mm_sad_epu8(t2,q2));
}

// Batched coarse shortlist over up to 4 queries at a time on AVX2 (fits in 16 YMM regs).
PUTGD_EMOJI_TARGET_AVX2
void shortlistCoarseBatchAvx2(const uint8_t* summaries,const uint8_t* rgbBuf,const uint32_t* origIds,
                              int stride,CoarseQuery* queries,int qCount,int coarseKeep){
 for(int base=0;base<qCount;base+=4){
  const int n=std::min(4,qCount-base);
  CoarseQuery* qs=queries+base;
  int minLo=INT_MAX,maxHi=0,maxLo=0,minHi=INT_MAX;
  __m256i q0[4],q1[4];
  __m128i q2[4];
  int boundLimit[4];
  alignas(16) int sadLim[4]={INT_MAX,INT_MAX,INT_MAX,INT_MAX};
  for(int q=0;q<n;++q){
   auto& cq=qs[q];
   cq.heap->clear();
   cq.heap->reserve(size_t(coarseKeep));
   minLo=std::min(minLo,cq.lo);
   maxHi=std::max(maxHi,cq.hi);
   maxLo=std::max(maxLo,cq.lo);
   minHi=std::min(minHi,cq.hi);
   q0[q]=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(cq.sum80));
   q1[q]=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(cq.sum80+32));
   q2[q]=_mm_loadu_si128(reinterpret_cast<const __m128i*>(cq.sum80+64));
   int initBound=cq.capLimit;
   const int span=cq.hi-cq.lo;
   if(initBound==INT_MAX&&span>coarseKeep){
    int maxProbe=0;
    const int step=span/coarseKeep;
    for(int p=0,idx=cq.lo;p<coarseKeep;++p,idx+=step){
     const int s=differencesAvx2(rgbBuf+size_t(origIds[size_t(idx)])*stride,cq.rgb,stride);
     if(s>maxProbe)maxProbe=s;
    }
    initBound=maxProbe;
   }
   boundLimit[q]=initBound;
   sadLim[q]=initBound<INT_MAX?((initBound+summary5x5Slack)>>2):INT_MAX;
  }
  if(minLo>=maxHi)continue;
  const int midLo=std::min(maxLo,maxHi);
  const int midHi=std::max(midLo,std::min(minHi,maxHi));
  for(int k=minLo;k<midLo;++k){
   const uint8_t* ts=summaries+size_t(k)*summary5x5Stride;
   const __m256i t0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts));
   const __m256i t1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts+32));
   const __m128i t2=_mm_loadu_si128(reinterpret_cast<const __m128i*>(ts+64));
   const uint8_t* tRgb=nullptr;
   int origT=-1;
   for(int q=0;q<n;++q){
    auto& cq=qs[q];
    if(k<cq.lo||k>=cq.hi)continue;
    if(sad80Avx2(t0,t1,t2,q0[q],q1[q],q2[q])>sadLim[q])continue;
    if(!tRgb){origT=int(origIds[size_t(k)]);tRgb=rgbBuf+size_t(origT)*stride;}
    const int sum=differencesBoundedAvx2(tRgb,cq.rgb,stride,boundLimit[q]);
    if(sum>cq.capLimit)continue;
    if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front()){
     heapTake(*cq.heap,sum,origT,coarseKeep);
     if(int(cq.heap->size())==coarseKeep){
      boundLimit[q]=cq.heap->front().first;
      sadLim[q]=(boundLimit[q]+summary5x5Slack)>>2;
     }
    }
   }
  }
  if(n==4){
   for(int k=midLo;k<midHi;++k){
    const uint8_t* ts=summaries+size_t(k)*summary5x5Stride;
    const __m256i t0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts));
    const __m256i t1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts+32));
    const __m128i t2=_mm_loadu_si128(reinterpret_cast<const __m128i*>(ts+64));
    const __m128i s0=sad80VecAvx2(t0,t1,t2,q0[0],q1[0],q2[0]);
    const __m128i s1=sad80VecAvx2(t0,t1,t2,q0[1],q1[1],q2[1]);
    const __m128i s2=sad80VecAvx2(t0,t1,t2,q0[2],q1[2],q2[2]);
    const __m128i s3=sad80VecAvx2(t0,t1,t2,q0[3],q1[3],q2[3]);
    const __m128i lo01=_mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(s0),_mm_castsi128_ps(s1),0x88));
    const __m128i lo23=_mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(s2),_mm_castsi128_ps(s3),0x88));
    const __m128i sad4=_mm_hadd_epi32(lo01,lo23);
    const __m128i gt=_mm_cmpgt_epi32(sad4,_mm_load_si128(reinterpret_cast<const __m128i*>(sadLim)));
    uint32_t pass=uint32_t(_mm_movemask_ps(_mm_castsi128_ps(gt)))^0xFu;
    if(!pass)continue;
    const int origT=int(origIds[size_t(k)]);
    const uint8_t* tRgb=rgbBuf+size_t(origT)*stride;
    do{
     const int q=__builtin_ctz(pass);
     pass&=pass-1;
     auto& cq=qs[q];
     const int sum=differencesBoundedAvx2(tRgb,cq.rgb,stride,boundLimit[q]);
     if(sum>cq.capLimit)continue;
     if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front()){
      heapTake(*cq.heap,sum,origT,coarseKeep);
      if(int(cq.heap->size())==coarseKeep){
       boundLimit[q]=cq.heap->front().first;
       sadLim[q]=(boundLimit[q]+summary5x5Slack)>>2;
      }
     }
    }while(pass);
   }
  }else{
   for(int k=midLo;k<midHi;++k){
    const uint8_t* ts=summaries+size_t(k)*summary5x5Stride;
    const __m256i t0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts));
    const __m256i t1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts+32));
    const __m128i t2=_mm_loadu_si128(reinterpret_cast<const __m128i*>(ts+64));
    const uint8_t* tRgb=nullptr;
    int origT=-1;
    for(int q=0;q<n;++q){
     auto& cq=qs[q];
     if(sad80Avx2(t0,t1,t2,q0[q],q1[q],q2[q])>sadLim[q])continue;
     if(!tRgb){origT=int(origIds[size_t(k)]);tRgb=rgbBuf+size_t(origT)*stride;}
     const int sum=differencesBoundedAvx2(tRgb,cq.rgb,stride,boundLimit[q]);
     if(sum>cq.capLimit)continue;
     if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front()){
      heapTake(*cq.heap,sum,origT,coarseKeep);
      if(int(cq.heap->size())==coarseKeep){
       boundLimit[q]=cq.heap->front().first;
       sadLim[q]=(boundLimit[q]+summary5x5Slack)>>2;
      }
     }
    }
   }
  }
  for(int k=midHi;k<maxHi;++k){
   const uint8_t* ts=summaries+size_t(k)*summary5x5Stride;
   const __m256i t0=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts));
   const __m256i t1=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ts+32));
   const __m128i t2=_mm_loadu_si128(reinterpret_cast<const __m128i*>(ts+64));
   const uint8_t* tRgb=nullptr;
   int origT=-1;
   for(int q=0;q<n;++q){
    auto& cq=qs[q];
    if(k<cq.lo||k>=cq.hi)continue;
    if(sad80Avx2(t0,t1,t2,q0[q],q1[q],q2[q])>sadLim[q])continue;
    if(!tRgb){origT=int(origIds[size_t(k)]);tRgb=rgbBuf+size_t(origT)*stride;}
    const int sum=differencesBoundedAvx2(tRgb,cq.rgb,stride,boundLimit[q]);
    if(sum>cq.capLimit)continue;
    if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front()){
     heapTake(*cq.heap,sum,origT,coarseKeep);
     if(int(cq.heap->size())==coarseKeep){
      boundLimit[q]=cq.heap->front().first;
      sadLim[q]=(boundLimit[q]+summary5x5Slack)>>2;
     }
    }
   }
  }
 }
}

PUTGD_EMOJI_TARGET_AVX2
void compositeCoarseAvx2(const uint8_t* p,uint8_t* o,int n,const UnderTable& under,const InkBounds& ib,int& inked,int& coloured){
 const __m128i packRgbaToRgb=_mm_setr_epi8(0,1,2,4,5,6,8,9,10,12,13,14,-1,-1,-1,-1);
 const __m128i thresh=_mm_set1_epi8(chromaMinimum);
 const __m128i lo0=_mm_set1_epi8(char(ib.loLim[0])),lo1=_mm_set1_epi8(char(ib.loLim[1])),lo2=_mm_set1_epi8(char(ib.loLim[2]));
 const __m128i hi0=_mm_set1_epi8(char(ib.hiLim[0])),hi1=_mm_set1_epi8(char(ib.hiLim[1])),hi2=_mm_set1_epi8(char(ib.hiLim[2]));
 const __m128i zero=_mm_setzero_si128();
 int i=0;
 for(;i+4<=n;i+=4){
  const __m128i px=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+4*i));
  const __m128i u=_mm_setr_epi32(
   int(under.rgba[p[4*i+3]]),int(under.rgba[p[4*i+7]]),int(under.rgba[p[4*i+11]]),int(under.rgba[p[4*i+15]]));
  const __m128i comp=_mm_adds_epu8(px,u);
  _mm_storeu_si128(reinterpret_cast<__m128i*>(o+3*i),_mm_shuffle_epi8(comp,packRgbaToRgb));
 }
 for(;i<n;++i){
  const int a=p[4*i+3];
  for(int c=0;c<3;++c)o[3*i+c]=uint8_t(std::min(255,int(p[4*i+c])+int(under.ch[c][a])));
 }
 int inCnt=0,colCnt=0;
 i=0;
 for(;i+16<=n;i+=16){
  __m128i r,g,b;
  deinterleaveRgb16(o+3*i,r,g,b);
  const __m128i d=_mm_or_si128(
   _mm_or_si128(_mm_subs_epu8(lo0,r),_mm_subs_epu8(r,hi0)),
   _mm_or_si128(_mm_or_si128(_mm_subs_epu8(lo1,g),_mm_subs_epu8(g,hi1)),
                _mm_or_si128(_mm_subs_epu8(lo2,b),_mm_subs_epu8(b,hi2))));
  const __m128i inkMask=_mm_andnot_si128(_mm_cmpeq_epi8(d,zero),_mm_set1_epi8(-1));
  const int inkBits=_mm_movemask_epi8(inkMask);
  if(inkBits){
   inCnt+=__builtin_popcount(unsigned(inkBits));
   const __m128i mx=_mm_max_epu8(_mm_max_epu8(r,g),b);
   const __m128i mn=_mm_min_epu8(_mm_min_epu8(r,g),b);
   const __m128i diff=_mm_sub_epi8(mx,mn);
   const __m128i colMask=_mm_and_si128(inkMask,_mm_cmpeq_epi8(_mm_max_epu8(diff,thresh),diff));
   colCnt+=__builtin_popcount(unsigned(_mm_movemask_epi8(colMask)));
  }
 }
 for(;i<n;++i){
  if(ib.isInk(o+3*i)){++inCnt;colCnt+=colour(o+3*i);}
 }
 inked=inCnt;coloured=colCnt;
}
#endif

int fullDiffSse2(const uint8_t* p,const uint8_t* big4,int fn,const UnderTable& under,int bound){
#if defined(__SSE2__)
 const __m128i vZero=_mm_setzero_si128();
 const __m128i vRgbMask=_mm_setr_epi16(-1,-1,-1,0,-1,-1,-1,0);
 const __m128i vOnes=_mm_set1_epi16(1);
 __m128i acc=_mm_setzero_si128();
 int sum=0,i=0;
 const int fn2=fn&~1;
 while(i<fn2){
  const int chunkEnd=std::min(fn2,i+48);
  for(;i<chunkEnd;i+=2){
   const __m128i px=_mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p+4*i)),vZero);
   const __m128i bgx=_mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(big4+4*i)),vZero);
   const __m128i u=_mm_unpacklo_epi8(_mm_setr_epi32(int(under.rgba[p[4*i+3]]),int(under.rgba[p[4*(i+1)+3]]),0,0),vZero);
   const __m128i comp=_mm_add_epi16(px,u);
   const __m128i diff=_mm_and_si128(_mm_max_epi16(_mm_sub_epi16(comp,bgx),_mm_sub_epi16(bgx,comp)),vRgbMask);
   acc=_mm_add_epi32(acc,_mm_madd_epi16(diff,vOnes));
  }
  if(bound<INT_MAX||i==fn2){
   const __m128i s2=_mm_add_epi32(acc,_mm_shuffle_epi32(acc,0x4E));
   const __m128i s1=_mm_add_epi32(s2,_mm_shuffle_epi32(s2,0xB1));
   sum=_mm_cvtsi128_si32(s1);
   if(sum>=bound)return sum;
  }
 }
#else
 int sum=0,i=0;
#endif
 for(;i<fn&&sum<bound;++i){
  const int a=p[4*i+3];
  for(int c=0;c<3;++c)sum+=std::abs(int(p[4*i+c])+int(under.ch[c][a])-int(big4[4*i+c]));
 }
 return sum;
}

void shortlistCoarseBatchSse2(const uint8_t* summaries,const uint8_t* rgbBuf,const uint32_t* origIds,
                              int stride,CoarseQuery* queries,int qCount,int coarseKeep){
 int minLo=INT_MAX,maxHi=0;
 for(int q=0;q<qCount;++q){
  auto& cq=queries[q];
  cq.heap->clear();
  cq.heap->reserve(size_t(coarseKeep));
  minLo=std::min(minLo,cq.lo);
  maxHi=std::max(maxHi,cq.hi);
  int initBound=cq.capLimit;
  const int span=cq.hi-cq.lo;
  if(initBound==INT_MAX&&span>coarseKeep){
   int maxProbe=0;
   const int step=span/coarseKeep;
   for(int p=0,idx=cq.lo;p<coarseKeep;++p,idx+=step){
    const int s=differencesSse2(rgbBuf+size_t(origIds[size_t(idx)])*stride,cq.rgb,stride);
    if(s>maxProbe)maxProbe=s;
   }
   initBound=maxProbe;
  }
  cq.sadLimit=initBound<INT_MAX?((initBound+summary5x5Slack)>>2):INT_MAX;
 }
 if(minLo>=maxHi)return;
 for(int k=minLo;k<maxHi;++k){
  const uint8_t* ts=summaries+size_t(k)*summary5x5Stride;
  const uint8_t* tRgb=nullptr;
  int origT=-1;
  for(int q=0;q<qCount;++q){
   auto& cq=queries[q];
   if(k<cq.lo||k>=cq.hi)continue;
   if(differencesSse2(ts,cq.sum80,summary5x5Stride)>cq.sadLimit)continue;
   if(!tRgb){origT=int(origIds[size_t(k)]);tRgb=rgbBuf+size_t(origT)*stride;}
   const int sum=differencesSse2(tRgb,cq.rgb,stride);
   if(sum>cq.capLimit)continue;
   if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front()){
    heapTake(*cq.heap,sum,origT,coarseKeep);
    if(int(cq.heap->size())==coarseKeep)cq.sadLimit=(cq.heap->front().first+summary5x5Slack)>>2;
   }
  }
 }
}

// Computes a conservative upper bound (in 4 * coarseSum units) on
// 4 * coarseSum(t, bg) - fullSum(t, bg) across every template t and every
// background bg in [0, 255]^3, including query resampling rounding error.
// Returns -1 when side != 2 * coarseSide or templates are empty.
int computeCoarseToFullSlack(const EmojiTemplates& t){
 if(t.side()!=2*t.coarseSide()||t.count()<=0)return -1;
 const int cs=t.coarseSide(),fs=t.side();
 int maxTmplErr=0;
 for(int ti=0;ti<t.count();++ti){
  const uint8_t* cp=t.coarse(ti);
  const uint8_t* fp=t.pixels(ti);
  int err=0;
  for(int y=0;y<cs;++y){
   for(int x=0;x<cs;++x){
    const int ci=(y*cs+x)*4;
    const int ca=cp[ci+3],cinva=255-ca;
    const int q0=((2*y)*fs+2*x)*4,q1=q0+4,q2=((2*y+1)*fs+2*x)*4,q3=q2+4;
    const int fa0=fp[q0+3],fa1=fp[q1+3],fa2=fp[q2+3],fa3=fp[q3+3];
    const int aErr=std::abs(4*ca-(fa0+fa1+fa2+fa3));
    const bool exactA=(ca==0&&fa0==0&&fa1==0&&fa2==0&&fa3==0)||(ca==255&&fa0==255&&fa1==255&&fa2==255&&fa3==255);
    const int rErr=exactA?0:4;
    for(int c=0;c<3;++c){
     const int cf=cp[ci+c];
     const int clampErr=std::max(0,cf+cinva-255)*4;
     const int fgErr=std::abs(4*cf-(int(fp[q0+c])+int(fp[q1+c])+int(fp[q2+c])+int(fp[q3+c])));
     err+=fgErr+aErr+rErr+clampErr;
    }
   }
  }
  if(err>maxTmplErr)maxTmplErr=err;
 }
 return maxTmplErr+4*3*cs*cs;
}

class Matcher {
public:
 Matcher(const ColourView& image,const EmojiTemplates& templates,const EmojiOptions& options)
  :image_(image),t_(templates),o_(options){
#ifdef PUTGD_EMOJI_X86_SIMD
  avx2_=hasAvx2();
#endif
  if(t_.side()==2*t_.coarseSide()&&t_.count()>0&&t_.coarseToFullSlack()>=0)
   coarseToFullSlack_=t_.coarseToFullSlack();
 }
 struct Fit { double distance=9;int index=-1;Box box; };

 struct PreparedShortlist {
  Box box;
  Colour bg;
  Colour coarseBg;
  bool wasStreaming=false;
  int bgDelta=0;
  Box subBoxes[3];
  int subCount=0;
  int keep[3]={0,0,0};
  int lo[3]={0,0,0},hi[3]={0,0,0};
  bool capped[3]={false,false,false};
  std::vector<HeapPair> coarse[3];
 };

 double contrast(int t,const Colour& bg)const{
  const int n=t_.side()*t_.side();const uint8_t* p=t_.pixels(t);double sum=0,weight=0;
  for(int i=0;i<n;++i){
   const double a=p[4*i+3]/255.0;
   sum+=std::max({std::abs(p[4*i]-a*bg.r),std::abs(p[4*i+1]-a*bg.g),std::abs(p[4*i+2]-a*bg.b)})/255;weight+=a;
  }
  return weight>0?sum/weight:0;
 }

 int laidBytes()const{return (t_.coarseSide()*t_.coarseSide()*3+31)/32*32;}
 static int laidKey(const Colour& bg){return (int(bg.r)>>2)<<12|(int(bg.g)>>2)<<6|(int(bg.b)>>2);}

 // Upper bound (in coarse-SAD units) on the difference caused by compositing
 // coarse templates on representative background a instead of candidate background b.
 static int bgCoarseDelta(const Colour& a,const Colour& b,int cn){
  const auto chDiff=[](double x,double y){
   return x==y?0:int(std::floor(std::abs(x-y)))+1;
  };
  return cn*(chDiff(a.r,b.r)+chDiff(a.g,b.g)+chDiff(a.b,b.b));
 }

 // Guaranteed coarse-distance upper bound for any template capable of achieving
 // full-size stretched distance <= o_.stretchedDistance. Disabled (INT_MAX) when
 // coarse-to-full consistency was not validated or diagnostic mode is enabled.
 int coarseStretchCap(int bgDelta)const{
  if(o_.keepCandidates||coarseToFullSlack_<0||o_.stretchedDistance>=1.0)return INT_MAX;
  const double dFullMax=o_.stretchedDistance*double(t_.side()*t_.side())*3.0*255.0;
  const double cap=std::ceil((dFullMax+double(coarseToFullSlack_))*0.25)+double(bgDelta);
  return cap>=double(INT_MAX)?INT_MAX:int(cap);
 }

 struct Laid {
  int key=-1;
  Colour repBg;
  bool hasSummary=false;
  Buffer<uint8_t> rgb;
  Buffer<float> shareSorted;
  Buffer<uint32_t> origIds;
  Buffer<uint8_t> summarySorted;  // 80 bytes per template, in shareSorted order
  struct Order { float share;uint32_t id; };
  Buffer<Order> order;
  Buffer<Order> bucketed;
 };

 const Laid& laidOn(const Colour& bg)const{
  const int key=laidKey(bg);
  if(laid_.key==key)return laid_;
  laid_.key=key;
  laid_.repBg=bg;
  const int count=t_.count(),cs=t_.coarseSide(),n=cs*cs,stride=laidBytes();
  laid_.hasSummary=(cs==10);
  const size_t rgbNeed=size_t(count)*stride+16;
  if(laid_.rgb.size()!=rgbNeed)laid_.rgb.resize(rgbNeed,0);
  const InkBounds ib=InkBounds::of(bg);
  const UnderTable under=UnderTable::of(bg);

  if(laid_.order.size()!=size_t(count))laid_.order.resize(size_t(count));
  std::array<int,257> bucketCount{};
  for(int t=0;t<count;++t){
   const uint8_t* p=t_.coarse(t);
   uint8_t* o=laid_.rgb.data()+size_t(t)*stride;
   int inked=0,coloured=0;
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_){
    compositeCoarseAvx2(p,o,n,under,ib,inked,coloured);
   }else
#endif
   {
    for(int i=0;i<n;++i){
     const int a=p[4*i+3];
     for(int c=0;c<3;++c)o[3*i+c]=uint8_t(std::min(255,int(p[4*i+c])+int(under.ch[c][a])));
     if(ib.isInk(o+3*i)){++inked;coloured+=colour(o+3*i);}
    }
   }
   std::memset(o+3*n,0,size_t(stride-3*n));
   const float sh=inked>0?float(coloured)/float(inked):float(t_.colour(t));
   laid_.order[size_t(t)]={sh,uint32_t(t)};
   const int bkt=std::clamp(int(sh*255.0f),0,255);
   ++bucketCount[size_t(bkt+1)];
  }
  for(int i=1;i<=256;++i)bucketCount[size_t(i)]+=bucketCount[size_t(i-1)];
  std::array<int,256> writePos;
  for(int i=0;i<256;++i)writePos[size_t(i)]=bucketCount[size_t(i)];

  if(laid_.shareSorted.size()!=size_t(count))laid_.shareSorted.resize(size_t(count));
  if(laid_.origIds.size()!=size_t(count))laid_.origIds.resize(size_t(count));
  if(laid_.bucketed.size()!=size_t(count))laid_.bucketed.resize(size_t(count));
  auto& bucketed=laid_.bucketed;
  for(int t=0;t<count;++t){
   const auto& ord=laid_.order[size_t(t)];
   const int bkt=std::clamp(int(ord.share*255.0f),0,255);
   bucketed[size_t(writePos[size_t(bkt)]++)]=ord;
  }
  for(int bkt=0;bkt<256;++bkt){
   const int lo=bucketCount[size_t(bkt)],hi=bucketCount[size_t(bkt+1)];
   if(hi-lo>1){
    std::sort(bucketed.begin()+lo,bucketed.begin()+hi,[](const Laid::Order& a,const Laid::Order& c){
     return a.share<c.share||(a.share==c.share&&a.id<c.id);
    });
   }
  }
  if(laid_.hasSummary){
   if(laid_.summarySorted.size()!=size_t(count)*summary5x5Stride)
    laid_.summarySorted.resize(size_t(count)*summary5x5Stride);
   for(int k=0;k<count;++k){
    const uint32_t id=bucketed[size_t(k)].id;
    laid_.shareSorted[size_t(k)]=bucketed[size_t(k)].share;
    laid_.origIds[size_t(k)]=id;
    const uint8_t* o=laid_.rgb.data()+size_t(id)*stride;
    uint8_t* sOut=laid_.summarySorted.data()+size_t(k)*summary5x5Stride;
#ifdef PUTGD_EMOJI_X86_SIMD
    if(avx2_)computeSummary5x5Avx2(o,sOut);
    else
#endif
    computeSummary5x5Scalar(o,sOut);
   }
  }else{
   for(int k=0;k<count;++k){
    laid_.shareSorted[size_t(k)]=bucketed[size_t(k)].share;
    laid_.origIds[size_t(k)]=bucketed[size_t(k)].id;
   }
  }
  return laid_;
 }

 void fillCoarseQueryImage(const Box& b,const Colour& bg,int capLimit,CoarseQuery& cq,std::vector<HeapPair>* heap)const{
  const int cs=t_.coarseSide(),cn=cs*cs,stride=laidBytes();
  float smallF[64*64*3];
  resampleViewRgb(image_,b,bg,cs,cs,smallF);
  for(int i=0;i<cn*3;++i)cq.rgb[i]=uint8_t(std::clamp(std::lround(smallF[i]),0L,255L));
  std::memset(cq.rgb+cn*3,0,size_t(stride-cn*3));
  const InkBounds ib=InkBounds::of(bg);
  int inked=0,coloured=0;
  for(int i=0;i<cn;++i)if(ib.isInk(cq.rgb+3*i)){++inked;coloured+=colour(cq.rgb+3*i);}
  const double share=inked>0?double(coloured)/double(inked):0.0;
  cq.queryShare=share;
  cq.loShare=float(share-o_.colourShare)-1e-5f;
  cq.hiShare=float(share+o_.colourShare)+1e-5f;
  cq.capLimit=capLimit;
  cq.inRangeCount=0;
  cq.heap=heap;
 }

 void prepareCoarseQuery(const Box& b,const Colour& bg,const Laid& laid,int capLimit,CoarseQuery& cq,std::vector<HeapPair>* heap)const{
  fillCoarseQueryImage(b,bg,capLimit,cq,heap);
  cq.lo=int(std::lower_bound(laid.shareSorted.begin(),laid.shareSorted.end(),cq.loShare)-laid.shareSorted.begin());
  cq.hi=int(std::upper_bound(laid.shareSorted.begin()+cq.lo,laid.shareSorted.end(),cq.hiShare)-laid.shareSorted.begin());
  while(cq.lo<cq.hi&&std::abs(double(laid.shareSorted[size_t(cq.lo)])-cq.queryShare)>o_.colourShare)++cq.lo;
  while(cq.hi>cq.lo&&std::abs(double(laid.shareSorted[size_t(cq.hi-1)])-cq.queryShare)>o_.colourShare)--cq.hi;
  if(laid.hasSummary){
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_)computeSummary5x5Avx2(cq.rgb,cq.sum80);
   else
#endif
   computeSummary5x5Scalar(cq.rgb,cq.sum80);
  }
 }

 void runCoarseBatch(const Laid& laid,CoarseQuery* queries,int qCount)const{
  if(qCount<=0)return;
  const int stride=laidBytes(),coarseKeep=std::max(1,o_.coarseShortlist);
  const uint8_t* rgbBuf=laid.rgb.data();
  if(laid.hasSummary){
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_){shortlistCoarseBatchAvx2(laid.summarySorted.data(),rgbBuf,laid.origIds.data(),stride,queries,qCount,coarseKeep);return;}
#endif
   shortlistCoarseBatchSse2(laid.summarySorted.data(),rgbBuf,laid.origIds.data(),stride,queries,qCount,coarseKeep);
   return;
  }
  for(int q=0;q<qCount;++q){
   auto& cq=queries[q];
   cq.heap->clear();cq.heap->reserve(size_t(coarseKeep));
   for(int k=cq.lo;k<cq.hi;++k){
    const int origT=int(laid.origIds[size_t(k)]);
    const uint8_t* tRgb=rgbBuf+size_t(origT)*stride;
#ifdef PUTGD_EMOJI_X86_SIMD
    const int sum=avx2_?differencesAvx2(tRgb,cq.rgb,stride):differencesSse2(tRgb,cq.rgb,stride);
#else
    const int sum=differencesSse2(tRgb,cq.rgb,stride);
#endif
    if(sum>cq.capLimit)continue;
    if(int(cq.heap->size())<coarseKeep||HeapPair{sum,origT}<cq.heap->front())heapTake(*cq.heap,sum,origT,coarseKeep);
   }
  }
 }

 // Single-pass streaming coarse shortlist for tiny background groups (1..2 candidates)
 // whose bg is not already in laid_: skips writing 2.5 MB laid_.rgb, summaries, and sorting.
 void runDirectStreamingGroup(const Colour& bg,CoarseQuery* queries,int qCount)const{
  if(qCount<=0)return;
  const int count=t_.count(),cs=t_.coarseSide(),n=cs*cs,stride=laidBytes();
  const int coarseKeep=std::max(1,o_.coarseShortlist);
  const InkBounds ib=InkBounds::of(bg);
  const UnderTable under=UnderTable::of(bg);
  float minLo=2.f,maxHi=-1.f;
  int boundLimit[coarseBatchMax];
  for(int q=0;q<qCount;++q){
   auto& cq=queries[q];
   cq.heap->clear();
   cq.heap->reserve(size_t(coarseKeep));
   cq.inRangeCount=0;
   minLo=std::min(minLo,cq.loShare);
   maxHi=std::max(maxHi,cq.hiShare);
   boundLimit[q]=cq.capLimit;
  }
  alignas(32) uint8_t tmpRgb[64*64*3+32];
  for(int t=0;t<count;++t){
   const uint8_t* p=t_.coarse(t);
   int inked=0,coloured=0;
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_){
    compositeCoarseAvx2(p,tmpRgb,n,under,ib,inked,coloured);
   }else
#endif
   {
    for(int i=0;i<n;++i){
     const int a=p[4*i+3];
     for(int c=0;c<3;++c)tmpRgb[3*i+c]=uint8_t(std::min(255,int(p[4*i+c])+int(under.ch[c][a])));
     if(ib.isInk(tmpRgb+3*i)){++inked;coloured+=colour(tmpRgb+3*i);}
    }
   }
   const float sh=inked>0?float(coloured)/float(inked):float(t_.colour(t));
   if(sh<minLo||sh>maxHi)continue;
   std::memset(tmpRgb+3*n,0,size_t(stride-3*n));
   for(int q=0;q<qCount;++q){
    auto& cq=queries[q];
    if(std::abs(double(sh)-cq.queryShare)>o_.colourShare)continue;
    ++cq.inRangeCount;
#ifdef PUTGD_EMOJI_X86_SIMD
    const int sum=avx2_?differencesBoundedAvx2(tmpRgb,cq.rgb,stride,boundLimit[q]):differencesSse2(tmpRgb,cq.rgb,stride);
#else
    const int sum=differencesSse2(tmpRgb,cq.rgb,stride);
#endif
    if(sum>cq.capLimit)continue;
    if(int(cq.heap->size())<coarseKeep||HeapPair{sum,t}<cq.heap->front()){
     heapTake(*cq.heap,sum,t,coarseKeep);
     if(int(cq.heap->size())==coarseKeep)boundLimit[q]=cq.heap->front().first;
    }
   }
  }
 }

 void prepareShortlistBatch(const Box* boxes,const Colour* bgs,int n,int groupSize,PreparedShortlist* out,const Colour* forcedCoarseBg=nullptr)const{
  if(n<=0)return;
  const int cn=t_.coarseSide()*t_.coarseSide();
  if(coarseBatch_.size()<size_t(coarseBatchMax))coarseBatch_.resize(size_t(coarseBatchMax));
  CoarseQuery* batch=coarseBatch_.data();

  const Colour repHint=forcedCoarseBg?*forcedCoarseBg:bgs[0];
  // For tiny groups (<= 2 candidates) whose bg is not already cached in laid_,
  // stream directly from t_.coarse() without materializing the 2.5 MB laid_ tables.
  const bool useStreaming=(groupSize<=2&&n<=2&&laid_.key!=laidKey(repHint));
  if(useStreaming){
   const Colour coarseBg=repHint;
   int qCount=0;
   struct Ref { int cand;int sub; };
   Ref refs[coarseBatchMax];
   for(int i=0;i<n;++i){
    auto& ps=out[i];
    ps.box=boxes[i];ps.bg=bgs[i];
    ps.coarseBg=coarseBg;ps.wasStreaming=true;
    ps.bgDelta=bgCoarseDelta(coarseBg,ps.bg,cn);
    ps.subCount=0;
    if(o_.shortlist<1)continue;
    const int cap=coarseStretchCap(ps.bgDelta);
    const auto addSub=[&](const Box& sb,int keep){
     const int idx=ps.subCount++;
     ps.subBoxes[idx]=sb;
     ps.keep[idx]=keep;
     ps.capped[idx]=(cap<INT_MAX);
     fillCoarseQueryImage(sb,ps.bg,cap,batch[qCount],&ps.coarse[idx]);
     refs[qCount]={i,idx};
     ++qCount;
    };
    addSub(ps.box,o_.shortlist);
    if(ps.box.width()>1.15*ps.box.height()){
     const Box left{ps.box.x0,ps.box.y0,ps.box.x0+ps.box.height()-1,ps.box.y1};
     const Box right{ps.box.x1-ps.box.height()+1,ps.box.y0,ps.box.x1,ps.box.y1};
     addSub(left,std::max(1,o_.shortlist/2));
     addSub(right,std::max(1,o_.shortlist/2));
    }
   }
   runDirectStreamingGroup(coarseBg,batch,qCount);
   for(int q=0;q<qCount;++q){
    auto& ps=out[refs[q].cand];
    ps.lo[refs[q].sub]=0;
    ps.hi[refs[q].sub]=batch[q].inRangeCount;
   }
   return;
  }

  const auto& laid=laidOn(repHint);
  const Colour coarseBg=laid.repBg;
  int qCount=0;
  const auto flush=[&]{
   if(qCount>0){runCoarseBatch(laid,batch,qCount);qCount=0;}
  };
  for(int i=0;i<n;++i){
   auto& ps=out[i];
   ps.box=boxes[i];ps.bg=bgs[i];
   ps.coarseBg=coarseBg;ps.wasStreaming=false;
   ps.bgDelta=bgCoarseDelta(coarseBg,ps.bg,cn);
   ps.subCount=0;
   if(o_.shortlist<1)continue;
   const int cap=coarseStretchCap(ps.bgDelta);
   const auto addSub=[&](const Box& sb,int keep){
    if(qCount==coarseBatchMax)flush();
    const int idx=ps.subCount++;
    ps.subBoxes[idx]=sb;
    ps.keep[idx]=keep;
    ps.capped[idx]=(cap<INT_MAX);
    prepareCoarseQuery(sb,ps.bg,laid,cap,batch[qCount],&ps.coarse[idx]);
    ps.lo[idx]=batch[qCount].lo;ps.hi[idx]=batch[qCount].hi;
    ++qCount;
   };
   addSub(ps.box,o_.shortlist);
   if(ps.box.width()>1.15*ps.box.height()){
    const Box left{ps.box.x0,ps.box.y0,ps.box.x0+ps.box.height()-1,ps.box.y1};
    const Box right{ps.box.x1-ps.box.height()+1,ps.box.y0,ps.box.x1,ps.box.y1};
    addSub(left,std::max(1,o_.shortlist/2));
    addSub(right,std::max(1,o_.shortlist/2));
   }
  }
  flush();
 }

 double finishSubShortlist(const Box& sb,std::vector<HeapPair>& coarse,const Colour& bg,int bgDelta,int keep,std::vector<HeapPair>& out)const{
  if(keep<1||coarse.empty())return 9;
  std::sort(coarse.begin(),coarse.end());
  const int fs=t_.side(),fn=fs*fs;
  float bigF[64*64*3];
  resampleViewRgb(image_,sb,bg,fs,fs,bigF);
  alignas(32) uint8_t big4[64*64*4];
  for(int i=0;i<fn;++i){
   big4[4*i]=uint8_t(std::clamp(std::lround(bigF[3*i]),0L,255L));
   big4[4*i+1]=uint8_t(std::clamp(std::lround(bigF[3*i+1]),0L,255L));
   big4[4*i+2]=uint8_t(std::clamp(std::lround(bigF[3*i+2]),0L,255L));
   big4[4*i+3]=0;
  }
  const UnderTable under=UnderTable::of(bg);
  fullSums_.clear();
  fullSums_.reserve(size_t(keep));
  fullCandidates_.clear();
  fullCandidates_.reserve(coarse.size());
  const bool canCoarseBreak=(coarseToFullSlack_>=0);
  const qint64 fullSlack=qint64(coarseToFullSlack_)+qint64(bgDelta)*4;
  for(const auto& [coarseSum,t]:coarse){
   const int bound=int(fullSums_.size())<keep?INT_MAX:fullSums_.front()+1;
   if(canCoarseBreak&&bound<INT_MAX&&qint64(coarseSum)*4-fullSlack>=qint64(bound))break;
   const uint8_t* p=t_.pixels(t);
#ifdef PUTGD_EMOJI_X86_SIMD
   const int sum=avx2_?fullDiffAvx2(p,big4,fn,under,bound):fullDiffSse2(p,big4,fn,under,bound);
#else
   const int sum=fullDiffSse2(p,big4,fn,under,bound);
#endif
   if(sum<bound){
    fullCandidates_.push_back({sum,t});
    if(int(fullSums_.size())<keep){
     fullSums_.push_back(sum);
     std::push_heap(fullSums_.begin(),fullSums_.end());
    }else if(sum<fullSums_.front()){
     std::pop_heap(fullSums_.begin(),fullSums_.end());
     fullSums_.back()=sum;
     std::push_heap(fullSums_.begin(),fullSums_.end());
    }
   }
  }
  const int cut=int(fullSums_.size())<keep?INT_MAX:fullSums_.front();
  int nKept=0;
  for(const auto& item:fullCandidates_)if(item.first<=cut)++nKept;
  int closest=INT_MAX;
  if(nKept<=keep){
   for(const auto& item:fullCandidates_){
    if(item.first<=cut){
     closest=std::min(closest,item.first);
     out.push_back(item);
    }
   }
  }else{
   // Exact tie at the keep-th full-SAD boundary: replay the baseline descending
   // coarse-heap order to preserve identical tie selection.
   fullHeap_.clear();
   fullHeap_.reserve(size_t(keep+1));
   for(int idx=int(coarse.size())-1;idx>=0;--idx){
    const int t=coarse[size_t(idx)].second;
    const int bound=int(fullHeap_.size())<keep?INT_MAX:fullHeap_.front().first;
    const uint8_t* p=t_.pixels(t);
#ifdef PUTGD_EMOJI_X86_SIMD
    const int sum=avx2_?fullDiffAvx2(p,big4,fn,under,bound):fullDiffSse2(p,big4,fn,under,bound);
#else
    const int sum=fullDiffSse2(p,big4,fn,under,bound);
#endif
    if(sum<bound){
     fullHeap_.push_back({sum,t});
     std::push_heap(fullHeap_.begin(),fullHeap_.end());
     if(int(fullHeap_.size())>keep){
      std::pop_heap(fullHeap_.begin(),fullHeap_.end());
      fullHeap_.pop_back();
     }
    }
   }
   for(const auto& item:fullHeap_){
    closest=std::min(closest,item.first);
    out.push_back(item);
   }
  }
  return closest==INT_MAX?9:double(closest)/(double(fn)*3*255);
 }

 const PreparedBox* prepareScaledBox(const Box& b,const Colour& bg)const{
  const int w=b.width(),h=b.height(),s=t_.side();
  if(w<4||h<4)return nullptr;
  const uint32_t hash=(uint32_t(b.x0)*73856093u)^(uint32_t(b.y0)*19349663u)^(uint32_t(b.x1)*83492791u)^(uint32_t(b.y1)*2654435761u);
  uint32_t slot=hash&(boxHashMask_);
  while(boxHash_[slot]>=0){
   const auto& entry=preparedBoxes_[size_t(boxHash_[slot])];
   if(entry.box==b)return &entry;
   slot=(slot+1)&boxHashMask_;
  }
  const double scale=std::max(w,h)>s?double(s)/std::max(w,h):1.0;
  const int dw=std::max(4,int(std::lround(w*scale))),dh=std::max(4,int(std::lround(h*scale)));
  const int rStride=(dw+7)&~7;
  const int totalFloats=dh*rStride;
  const int offset=int(boxHaveR_.size());
  boxHaveR_.resize(size_t(offset+totalFloats),0.f);
  boxHaveG_.resize(size_t(offset+totalFloats),0.f);
  boxHaveB_.resize(size_t(offset+totalFloats),0.f);
  boxMinW_.resize(size_t(offset+totalFloats),0.f);
  float* hR=boxHaveR_.data()+offset;
  float* hG=boxHaveG_.data()+offset;
  float* hB=boxHaveB_.data()+offset;
  float* minW=boxMinW_.data()+offset;
  if(sat_.contains(b)){
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_)sat_.resampleToRowPaddedSoaAvx2(b,bg,dw,dh,rStride,hR,hG,hB,minW);
   else
#endif
   sat_.resampleToRowPaddedSoaScalar(b,bg,dw,dh,rStride,hR,hG,hB,minW);
  }else{
   const float bgr=float(bg.r),bgg=float(bg.g),bgb=float(bg.b);
   constexpr float inkThresh=0.1f*255.0f;
   float seen[64*64*3];
   resampleViewRgb(image_,b,bg,dw,dh,seen);
   for(int j=0;j<dh;++j){
    const int rowBase=j*rStride;
    for(int i=0;i<dw;++i){
     const int idx=j*dw+i;
     const float r=seen[3*idx],g=seen[3*idx+1],bl=seen[3*idx+2];
     hR[rowBase+i]=r;hG[rowBase+i]=g;hB[rowBase+i]=bl;
     const bool inked=std::abs(r-bgr)>inkThresh||std::abs(g-bgg)>inkThresh||std::abs(bl-bgb)>inkThresh;
     minW[rowBase+i]=inked?1.0f:0.0f;
    }
   }
  }
  const int idx=int(preparedBoxes_.size());
  preparedBoxes_.push_back({b,dw,dh,totalFloats,offset});
  if(idx<int(boxHash_.size())/2){
   boxHash_[slot]=idx;
   boxHashUsed_.push_back(int(slot));
  }
  return &preparedBoxes_.back();
 }

 double scoreBox(const CompositedTemplateView& ct,const Box& box,const Colour& bg,bool isNativeScale,double limit)const{
  if(isNativeScale&&directPatch_.contains(box)){
#ifdef PUTGD_EMOJI_X86_SIMD
   if(avx2_)return nativeScorePatchAvx2(ct,directPatch_,box,limit);
#endif
   return nativeScorePatchSse2(ct,directPatch_,box,limit);
  }
  const PreparedBox* pb=prepareScaledBox(box,bg);
  if(!pb)return 9.0;
#ifdef PUTGD_EMOJI_X86_SIMD
  if(avx2_)return nativeScoreFlatAvx2(ct,boxHaveR_.data()+pb->offset,boxHaveG_.data()+pb->offset,boxHaveB_.data()+pb->offset,boxMinW_.data()+pb->offset,pb->totalFloats,limit);
#endif
  return nativeScoreFlatSse2(ct,boxHaveR_.data()+pb->offset,boxHaveG_.data()+pb->offset,boxHaveB_.data()+pb->offset,boxMinW_.data()+pb->offset,pb->totalFloats,limit);
 }

 CompositedTemplateView getCompositedTemplate(int t,int dw,int dh,const Colour& bg)const{
  const int s=t_.side();
  CompositedTemplateView view=ct_.view();
#ifdef PUTGD_EMOJI_X86_SIMD
  if(avx2_)resampleAndCompositeAvx2(t_.pixels(t),s,dw,dh,bg,view);
  else
#endif
  resampleAndCompositeSse2(t_.pixels(t),s,dw,dh,bg,view);
  ct_.dw=view.dw;ct_.dh=view.dh;ct_.rowStride=view.rowStride;
  return view;
 }

 int shapes(int t,const Box& b,std::array<Box,7>& out)const{
  const double aspect=t_.aspect(t);
  const int pw=std::max(4,int(std::lround(aspect*b.height()))),ph=std::max(4,int(std::lround(b.width()/aspect)));
  int n=0;
  if(std::abs(std::log(double(b.width())/b.height()/aspect))<0.2)out[size_t(n++)]=b;
  for(const int x0:{b.x0,b.x1-pw+1,(b.x0+b.x1+1)/2-pw/2})out[size_t(n++)]={x0,b.y0,x0+pw-1,b.y1};
  for(const int y0:{b.y0,b.y1-ph+1,(b.y0+b.y1+1)/2-ph/2})out[size_t(n++)]={b.x0,y0,b.x1,y0+ph-1};
  smallSort(out.begin(),out.begin()+n,[](const Box& a,const Box& c){return a<c;});
  return int(std::unique(out.begin(),out.begin()+n)-out.begin());
 }

 Fit bestFromPrepared(PreparedShortlist& ps)const{
  // Two-tier exact cap verification: if every sub-query was empty under the proven
  // coarseStretchCap(), no template can achieve stretched <= o_.stretchedDistance.
  bool anySurvived=false;
  for(int i=0;i<ps.subCount;++i)if(!ps.coarse[i].empty()){anySurvived=true;break;}
  if(!anySurvived){lastStretched_=9;return {};}

  // First evaluate full-size distances on the capped survivors. Since every
  // template excluded by coarseStretchCap() is mathematically guaranteed to have
  // full-size distance > o_.stretchedDistance, if no survivor passes stretchedDistance
  // we can return immediately without any uncapped re-scan.
  double subStretched[3]={9,9,9};
  double stretched=9;
  for(int i=0;i<ps.subCount;++i){
   subFull_[i].clear();
   subStretched[i]=finishSubShortlist(ps.subBoxes[i],ps.coarse[i],ps.bg,ps.bgDelta,ps.keep[i],subFull_[i]);
   stretched=std::min(stretched,subStretched[i]);
  }
  lastStretched_=stretched;
  if(stretched>o_.stretchedDistance)return {};

  // Only when at least one sub-query passed stretchedDistance, check whether any
  // sub-query was capped short of coarseKeep; re-run only those specific sub-queries
  // uncapped against the exact same representative background ps.coarseBg, replacing
  // (never appending to) each re-run sub-query's shortlist.
  const int coarseKeep=std::max(1,o_.coarseShortlist);
  int rerunIndices[3];
  int rerunCount=0;
  for(int i=0;i<ps.subCount;++i){
   const int want=std::min(coarseKeep,ps.hi[i]-ps.lo[i]);
   if(ps.capped[i]&&int(ps.coarse[i].size())<want)rerunIndices[rerunCount++]=i;
  }
  if(rerunCount>0){
   if(int(coarseBatch_.size())<rerunCount)coarseBatch_.resize(size_t(rerunCount));
   if(ps.wasStreaming){
    for(int r=0;r<rerunCount;++r){
     const int i=rerunIndices[r];
     fillCoarseQueryImage(ps.subBoxes[i],ps.bg,INT_MAX,coarseBatch_[size_t(r)],&ps.coarse[i]);
     ps.capped[i]=false;
    }
    runDirectStreamingGroup(ps.coarseBg,coarseBatch_.data(),rerunCount);
   }else{
    const auto& laid=laidOn(ps.coarseBg);
    for(int r=0;r<rerunCount;++r){
     const int i=rerunIndices[r];
     prepareCoarseQuery(ps.subBoxes[i],ps.bg,laid,INT_MAX,coarseBatch_[size_t(r)],&ps.coarse[i]);
     ps.capped[i]=false;
    }
    runCoarseBatch(laid,coarseBatch_.data(),rerunCount);
   }
   for(int r=0;r<rerunCount;++r){
    const int i=rerunIndices[r];
    subFull_[i].clear();
    subStretched[i]=finishSubShortlist(ps.subBoxes[i],ps.coarse[i],ps.bg,ps.bgDelta,ps.keep[i],subFull_[i]);
   }
   stretched=9;
   for(int i=0;i<ps.subCount;++i)stretched=std::min(stretched,subStretched[i]);
   lastStretched_=stretched;
  }

  shortlistItems_.clear();
  for(int i=0;i<ps.subCount;++i)
   shortlistItems_.insert(shortlistItems_.end(),subFull_[i].begin(),subFull_[i].end());

  std::sort(shortlistItems_.begin(),shortlistItems_.end(),[](const HeapPair& a,const HeapPair& c){
   return a.second<c.second||(a.second==c.second&&a.first<c.first);
  });
  shortlistItems_.erase(std::unique(shortlistItems_.begin(),shortlistItems_.end(),[](const HeapPair& a,const HeapPair& c){
   return a.second==c.second;
  }),shortlistItems_.end());
  std::sort(shortlistItems_.begin(),shortlistItems_.end());

  const Box& b=ps.box;
  const Colour& bg=ps.bg;
  const int s=t_.side();

  Box directUnion{INT_MAX,INT_MAX,INT_MIN,INT_MIN};
  Box scaledUnion{INT_MAX,INT_MAX,INT_MIN,INT_MIN};
  bool anyDirect=false,anyScaled=false;

  const size_t nShort=shortlistItems_.size();
  allShapes_.clear();
  allShapes_.reserve(nShort*7);
  shapeRanges_.resize(nShort);

  std::array<Box,7> rawShapes;
  for(size_t si=0;si<nShort;++si){
   const int t=shortlistItems_[si].second;
   const int sn=shapes(t,b,rawShapes);
   const int start=int(allShapes_.size());
   for(int i=0;i<sn;++i){
    const Box& sh=rawShapes[size_t(i)];
    const int w=sh.width(),h=sh.height();
    if(w<4||h<4)continue;
    const bool nat=(std::max(w,h)<=s);
    const double scale=nat?1.0:double(s)/std::max(w,h);
    const int dw=nat?w:std::max(4,int(std::lround(w*scale)));
    const int dh=nat?h:std::max(4,int(std::lround(h*scale)));
    allShapes_.push_back({sh,dw,dh,nat});
    if(nat){
     anyDirect=true;
     directUnion.x0=std::min(directUnion.x0,sh.x0-1);directUnion.y0=std::min(directUnion.y0,sh.y0-1);
     directUnion.x1=std::max(directUnion.x1,sh.x1+1);directUnion.y1=std::max(directUnion.y1,sh.y1+1);
    }else{
     anyScaled=true;
     scaledUnion.x0=std::min(scaledUnion.x0,sh.x0-1);scaledUnion.y0=std::min(scaledUnion.y0,sh.y0-1);
     scaledUnion.x1=std::max(scaledUnion.x1,sh.x1+1);scaledUnion.y1=std::max(scaledUnion.y1,sh.y1+1);
    }
   }
   const int end=int(allShapes_.size());
   smallSort(allShapes_.begin()+start,allShapes_.begin()+end,[](const ShapeItem& a,const ShapeItem& c){
    return std::tie(a.dw,a.dh,a.box)<std::tie(c.dw,c.dh,c.box);
   });
   shapeRanges_[si]={start,end};
  }

  if(anyDirect&&(directUnion.width()>s||directUnion.height()>s)){
   scaledUnion.x0=std::min(scaledUnion.x0,directUnion.x0);scaledUnion.y0=std::min(scaledUnion.y0,directUnion.y0);
   scaledUnion.x1=std::max(scaledUnion.x1,directUnion.x1);scaledUnion.y1=std::max(scaledUnion.y1,directUnion.y1);
   anyScaled=true;
  }

  directPatch_.valid=false;
  if(anyDirect)directPatch_.build(image_,directUnion,bg);

  sat_.valid=false;
  preparedBoxes_.clear();
  boxHaveR_.clear();boxHaveG_.clear();boxHaveB_.clear();boxMinW_.clear();
  for(const int slot:boxHashUsed_)boxHash_[size_t(slot)]=-1;
  boxHashUsed_.clear();
  if(anyScaled)sat_.build(image_,scaledUnion);

  std::array<Fit,4> fits;
  int fitCount=0;
  const auto fitBetter=[](const Fit& a,const Fit& c){return a.distance<c.distance||(a.distance==c.distance&&a.index<c.index);};

  for(size_t si=0;si<nShort;++si){
   const int t=shortlistItems_[si].second;
   const auto [start,end]=shapeRanges_[si];
   Fit mine;
   int lastDw=-1,lastDh=-1;
   CompositedTemplateView ctView;
   const double top4Cap=fitCount==4?fits[3].distance:9.0;
   for(int i=start;i<end;++i){
    const auto& sd=allShapes_[size_t(i)];
    if(sd.dw!=lastDw||sd.dh!=lastDh){
     ctView=getCompositedTemplate(t,sd.dw,sd.dh,bg);
     lastDw=sd.dw;lastDh=sd.dh;
    }
    const double limit=std::min(mine.distance,top4Cap)+1e-9;
    const double d=scoreBox(ctView,sd.box,bg,sd.nativeScale,limit);
    if(d<mine.distance||(d==mine.distance&&sd.box<mine.box))mine={d,t,sd.box};
   }
   if(mine.index>=0){
    if(fitCount<4){
     fits[size_t(fitCount++)]=mine;
     smallSort(fits.begin(),fits.begin()+fitCount,fitBetter);
    }else if(fitBetter(mine,fits[3])){
     fits[3]=mine;
     smallSort(fits.begin(),fits.begin()+4,fitBetter);
    }
   }
  }

  Fit fit;
  struct NudgeItem { Box box;int order; };
  for(int fi=0;fi<fitCount;++fi){
   Fit mine=fits[size_t(fi)];
   int mineOrder=-1;
   const Box c=mine.box;
   // Evaluate pairs sharing identical (dw, dh) back-to-back to reuse ctView,
   // while tagging each move with its canonical edge/step order (0..7) so exact
   // score ties keep the same box as the original edge loop.
   const std::array<NudgeItem,8> nudges={
    NudgeItem{Box{c.x0-1,c.y0,c.x1,c.y1},0},NudgeItem{Box{c.x0,c.y0,c.x1+1,c.y1},5},
    NudgeItem{Box{c.x0+1,c.y0,c.x1,c.y1},1},NudgeItem{Box{c.x0,c.y0,c.x1-1,c.y1},4},
    NudgeItem{Box{c.x0,c.y0-1,c.x1,c.y1},2},NudgeItem{Box{c.x0,c.y0,c.x1,c.y1+1},7},
    NudgeItem{Box{c.x0,c.y0+1,c.x1,c.y1},3},NudgeItem{Box{c.x0,c.y0,c.x1,c.y1-1},6},
   };
   int lastDw=-1,lastDh=-1;
   CompositedTemplateView ctView;
   for(const auto& moved:nudges){
    const int w=moved.box.width(),h=moved.box.height();
    if(w<4||h<4)continue;
    const bool nat=(std::max(w,h)<=s);
    const double scale=nat?1.0:double(s)/std::max(w,h);
    const int dw=nat?w:std::max(4,int(std::lround(w*scale)));
    const int dh=nat?h:std::max(4,int(std::lround(h*scale)));
    if(dw!=lastDw||dh!=lastDh){
     ctView=getCompositedTemplate(mine.index,dw,dh,bg);
     lastDw=dw;lastDh=dh;
    }
    const double nudgeCap=o_.keepCandidates?9.0:o_.distance;
    const double limit=std::min({mine.distance,fit.distance,nudgeCap})+1e-9;
    const double d=scoreBox(ctView,moved.box,bg,nat,limit);
    if(d<mine.distance||(d==mine.distance&&moved.order<mineOrder)){
     mine={d,mine.index,moved.box};
     mineOrder=moved.order;
    }
   }
   if(fitBetter(mine,fit))fit=mine;
  }
  return fit;
 }

 Fit best(const Box& b,const Colour& bg,const Colour& coarseBg)const{
  PreparedShortlist ps;
  prepareShortlistBatch(&b,&bg,1,1,&ps,&coarseBg);
  return bestFromPrepared(ps);
 }

private:
 struct ShapeItem { Box box;int dw,dh;bool nativeScale; };
 static constexpr size_t boxHashSize_=512;
 static constexpr uint32_t boxHashMask_=boxHashSize_-1;
 const ColourView& image_;
 const EmojiTemplates& t_;
 const EmojiOptions& o_;
 bool avx2_=false;
 int coarseToFullSlack_=-1;
 mutable Laid laid_;
 mutable Buffer<CoarseQuery> coarseBatch_;
 mutable std::vector<int> fullSums_;
 mutable std::vector<HeapPair> fullCandidates_,fullHeap_,shortlistItems_;
 mutable std::vector<HeapPair> subFull_[3];
 mutable std::vector<ShapeItem> allShapes_;
 mutable std::vector<std::pair<int,int>> shapeRanges_;
 mutable DirectPatch directPatch_;
 mutable IntegralPatch sat_;
 mutable std::vector<PreparedBox> preparedBoxes_;
 mutable std::array<int,boxHashSize_> boxHash_=[]{std::array<int,boxHashSize_> a;a.fill(-1);return a;}();
 mutable std::vector<int> boxHashUsed_;
 mutable Buffer<float> boxHaveR_,boxHaveG_,boxHaveB_,boxMinW_;
 mutable CompositedTemplate ct_;
public:
 mutable double lastStretched_=9;   // measurements: the closest stretched template of the last glyph
};
}

bool EmojiTemplates::load(const uint8_t* data,qsizetype bytes){
 *this={};
 if(!data||bytes<48||std::memcmp(data,"PGEM",4)!=0||u32(data+4)!=1||u32(data+36)!=0||u32(data+40)!=0||u32(data+44)!=0)return false;
 const qint64 count=u32(data+8),side=u32(data+12),coarse=u32(data+16),stringOffset=u32(data+20),stringBytes=u32(data+24),coarseOffset=u32(data+28),pixelOffset=u32(data+32);
 if(count<=0||count>100000||side<4||side>64||coarse<2||coarse>side)return false;
 if(stringOffset!=48+12*count||stringOffset+stringBytes>coarseOffset||coarseOffset+count*coarse*coarse*4>pixelOffset||pixelOffset+count*side*side*4!=bytes)return false;
 for(qint64 i=0;i<count;++i){
  const auto* entry=data+48+12*i;
  if(entry[4]==0||qint64(u32(entry))+entry[4]>stringBytes||u16(entry+6)==0||entry[9]>1||u16(entry+10)!=0)return false;
 }
 data_=data;entries_=data+48;strings_=data+stringOffset;coarse_=data+coarseOffset;pixels_=data+pixelOffset;
 count_=int(count);side_=int(side);coarseSide_=int(coarse);stringBytes_=stringBytes;bytes_=bytes;
 coarseToFullSlack_=-1;
 if(side_==2*coarseSide_&&count_>0&&count_<=1024){
  const int slack=computeCoarseToFullSlack(*this);
  if(slack>=0&&slack<=coarseSide_*coarseSide_*3*32)coarseToFullSlack_=slack;
 }
 return true;
}
void EmojiTemplates::release()const{
 if(!mapped_||!data_)return;
 const qint64 page=::sysconf(_SC_PAGESIZE);if(page<=0)return;
 const auto start=reinterpret_cast<quintptr>(data_),end=start+quintptr(bytes_);
 const quintptr first=(start+quintptr(page)-1)/quintptr(page)*quintptr(page),last=end/quintptr(page)*quintptr(page);
 if(last>first)::madvise(reinterpret_cast<void*>(first),size_t(last-first),MADV_DONTNEED);
}
QString EmojiTemplates::text(int index)const{const auto* e=entries_+12*index;return QString::fromUtf8(reinterpret_cast<const char*>(strings_+u32(e)),e[4]);}
int EmojiTemplates::style(int index)const{return entries_[12*index+5];}
double EmojiTemplates::aspect(int index)const{return u16(entries_+12*index+6)/1024.0;}
double EmojiTemplates::colour(int index)const{return entries_[12*index+8]/255.0;}
bool EmojiTemplates::shape(int index)const{return entries_[12*index+9]&1;}

EmojiScan findEmoji(const ColourView& image,const EmojiTemplates& templates,const EmojiOptions& options,const std::function<bool()>& stop){
 EmojiScan scan;
 if(!image.valid()||templates.count()==0)return scan;
 int runs=1<<20;  // runs of colour pixels, for every pass of this scan together
 Buffer<Box> found0;
 if(!scanSeeds(image,{0,0,image.width-1,image.height-1},nullptr,runs,stop,found0))scan.cut=true;
 Buffer<Box> seeds;
 for(const auto& seed:found0){
  if(seed.side()<=options.maximumSize){seeds.push_back(seed);continue;}
  if(scan.cut||(stop&&stop())){scan.cut=true;continue;}
  double share=0;const auto flat=regionColour(image,seed,share);
  const uint8_t dominant[3]={uint8_t(std::lround(flat.r)),uint8_t(std::lround(flat.g)),uint8_t(std::lround(flat.b))};
  if(share<0.75||!colour(dominant)){if(image.done)image.done(seed.y0,seed.y1+1);continue;}
  const InkBounds insideBounds=InkBounds::of(flat);
  Buffer<Box> parts;
  if(!scanSeeds(image,seed,&insideBounds,runs,stop,parts))scan.cut=true;
  for(const auto& part:parts)if(part.side()<=options.maximumSize)seeds.push_back(part);
 }
 struct Candidate { Box box;Colour bg; };
 Buffer<Candidate> candidates;
 const auto letGo=[&](const Box& b,int margin){if(image.done)image.done(std::max(0,b.y0-margin),std::min(image.height,b.y1+margin+1));};
 for(const auto& g:group(std::move(seeds),image.width,image.height,options.maximumSize,stop,scan.cut)){
  if(stop&&stop()){scan.cut=true;break;}
  if(g.side()>options.maximumSize||g.side()<2)continue;
  double share=0;const auto bg=background(image,g,share);
  if(share<flatShare){letGo(g,g.side());continue;}
  const auto box=grow(image,g,bg);
  letGo(g,g.side());
  if(box.side()<options.minimumSize||box.side()>options.maximumSize)continue;
  if(std::min(box.width(),box.height())<4)continue;
  if(int(candidates.size())>=options.maximumCandidates){scan.cut=true;break;}
  candidates.push_back({box,bg});
 }
 std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return Matcher::laidKey(a.bg)<Matcher::laidKey(b.bg);});
 Matcher matcher(image,templates,options);
 struct Found { Box box;double distance;int index; };
 Buffer<Found> found;

 constexpr int batchMax=8;
 Buffer<Matcher::PreparedShortlist> prepared(batchMax);
 Box batchBoxes[batchMax];
 Colour batchBgs[batchMax];

 bool stopped=false;
 for(size_t ci=0;ci<candidates.size()&&!stopped;){
  if(stop&&stop()){scan.cut=true;stopped=true;break;}
  const int key=Matcher::laidKey(candidates[ci].bg);
  size_t groupEnd=ci+1;
  while(groupEnd<candidates.size()&&Matcher::laidKey(candidates[groupEnd].bg)==key)++groupEnd;
  const int groupSize=int(groupEnd-ci);
  while(ci<groupEnd&&!stopped){
   if(stop&&stop()){scan.cut=true;stopped=true;break;}
   const int batchLen=std::min(batchMax,int(groupEnd-ci));
   for(int bi=0;bi<batchLen;++bi){
    batchBoxes[bi]=candidates[ci+size_t(bi)].box;
    batchBgs[bi]=candidates[ci+size_t(bi)].bg;
   }
   matcher.prepareShortlistBatch(batchBoxes,batchBgs,batchLen,groupSize,prepared.data());
   for(int bi=0;bi<batchLen&&!stopped;++bi){
    const auto& candidate=candidates[ci+size_t(bi)];
    if(stop&&stop()){scan.cut=true;stopped=true;break;}
    ++scan.candidates;
    if(options.keepCandidates){
     const Box& b=candidate.box;qint64 coloured=0;
     for(int y=b.y0;y<=b.y1;++y)for(int x=b.x0;x<=b.x1;++x)coloured+=colour(image.row(y)+3*x);
     scan.examined.append({QRect(QPoint(b.x0,b.y0),QPoint(b.x1,b.y1)),double(coloured)/(double(b.width())*b.height()),9});
    }
    int named=0;
    const Colour groupRepBg=prepared[size_t(bi)].coarseBg;
    const auto firstFit=matcher.bestFromPrepared(prepared[size_t(bi)]);
    if(options.keepCandidates){scan.examined.last().distance=firstFit.distance;scan.examined.last().stretched=matcher.lastStretched_;}
    std::vector<Box> pending;
    if(firstFit.index>=0&&firstFit.distance<=options.distance&&firstFit.box.side()>=options.minimumSize&&
       firstFit.distance<=options.relativeDistance*matcher.contrast(firstFit.index,candidate.bg)){
     found.push_back({firstFit.box,firstFit.distance,firstFit.index});++named;
     for(const Box side:{Box{candidate.box.x0,candidate.box.y0,firstFit.box.x0-1,candidate.box.y1},
                         Box{firstFit.box.x1+1,candidate.box.y0,candidate.box.x1,candidate.box.y1}})
      if(side.width()>=0.6*side.height()&&side.side()>=options.minimumSize)pending.push_back(side);
    }
    while(!pending.empty()&&named<4){
     if(stop&&stop()){scan.cut=true;stopped=true;break;}
     const Box rest=pending.back();pending.pop_back();
     const auto fit=matcher.best(rest,candidate.bg,groupRepBg);
     if(fit.index<0||fit.distance>options.distance||fit.box.side()<options.minimumSize)continue;
     if(fit.distance>options.relativeDistance*matcher.contrast(fit.index,candidate.bg))continue;
     found.push_back({fit.box,fit.distance,fit.index});++named;
     for(const Box side:{Box{rest.x0,rest.y0,fit.box.x0-1,rest.y1},Box{fit.box.x1+1,rest.y0,rest.x1,rest.y1}})
      if(side.width()>=0.6*side.height()&&side.side()>=options.minimumSize)pending.push_back(side);
    }
   }
   for(int bi=0;bi<batchLen;++bi)letGo(batchBoxes[bi],batchBoxes[bi].side());
   ci+=size_t(batchLen);
  }
 }
 std::sort(found.begin(),found.end(),[](const Found& a,const Found& b){return std::tie(a.distance,a.box.y0,a.box.x0)<std::tie(b.distance,b.box.y0,b.box.x0);});
 Buffer<Found> kept;
 for(const auto& f:found){
  bool overlaps=false;
  for(const auto& k:kept){
   const int ix=std::min(f.box.x1,k.box.x1)-std::max(f.box.x0,k.box.x0)+1,iy=std::min(f.box.y1,k.box.y1)-std::max(f.box.y0,k.box.y0)+1;
   if(ix>0&&iy>0&&qint64(ix)*iy>0.3*std::min(qint64(f.box.width())*f.box.height(),qint64(k.box.width())*k.box.height())){overlaps=true;break;}
  }
  if(!overlaps)kept.push_back(f);
 }
 std::sort(kept.begin(),kept.end(),[](const Found& a,const Found& b){return std::tie(a.box.y0,a.box.x0)<std::tie(b.box.y0,b.box.x0);});
 if(image.done)image.done(0,image.height);
 for(const auto& k:kept){
  if(templates.shape(k.index))continue;
  const QRect rect(QPoint(std::max(0,k.box.x0),std::max(0,k.box.y0)),QPoint(std::min(image.width-1,k.box.x1),std::min(image.height-1,k.box.y1)));
  scan.hits.append({templates.text(k.index),rect,k.distance,templates.style(k.index)});
 }
 return scan;
}
}
