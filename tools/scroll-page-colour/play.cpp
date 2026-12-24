// play page.ppm header.ppm|- bar.ppm|- H steps out.ppm  : draws the frames itself
// play - W H out.ppm                                    : raw BGRx frames on stdin
#include "core/ScrollTracker.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <fstream>
#include <sstream>
using namespace putgd::scroll;
struct Img { int w=0,h=0; std::vector<uint8_t> px; };
static Img load(const char* p){ Img i; FILE* f=fopen(p,"rb"); int m; if(!f||fscanf(f,"P6 %d %d %d",&i.w,&i.h,&m)!=3){fprintf(stderr,"bad %s\n",p);exit(2);} fgetc(f);
  std::vector<uint8_t> r(size_t(i.w)*i.h*3); if(fread(r.data(),1,r.size(),f)!=r.size())exit(2); fclose(f); i.px.resize(size_t(i.w)*i.h*4);
  for(size_t k=0;k<size_t(i.w)*i.h;++k){i.px[4*k]=r[3*k+2];i.px[4*k+1]=r[3*k+1];i.px[4*k+2]=r[3*k];i.px[4*k+3]=255;} return i;}
static void save(const char* p,const std::vector<uint8_t>& b,int w,long long h){ FILE* f=fopen(p,"wb"); fprintf(f,"P6 %d %lld 255\n",w,h); std::vector<uint8_t> r(size_t(w)*h*3);
  for(size_t k=0;k<size_t(w)*h;++k){r[3*k]=b[4*k+2];r[3*k+1]=b[4*k+1];r[3*k+2]=b[4*k];} fwrite(r.data(),1,r.size(),f); fclose(f);}
template<class T> long long filled(const T& t){ if constexpr(requires{t.filledCells;}) return t.filledCells; else return -1; }
template<class T> int mism(const T& t){ if constexpr(requires{t.mismatched;}) return t.mismatched; else return -1; }
static bool verbose=getenv("V")!=nullptr;
int main(int n,char**a){
  int W,H; std::vector<uint8_t> buf; const char* out; TrackerOptions o; o.maxOutputRows=60000;
  auto maskOf=[&](ScrollTracker&t,int i){ if(!verbose)return; int c,r; auto m=t.pinnedMask(c,r); std::string s; for(int y=0;y<r;++y){int k=0;for(int x=0;x<c;++x)k+=m[size_t(y)*c+x]; s+=k==0?'.':k==c?'#':char('0'+std::min(9,10*k/c));} fprintf(stderr,"%4d %s\n",i,s.c_str()); };
  if(!strcmp(a[1],"-")){ W=atoi(a[2]);H=atoi(a[3]);out=a[4]; MemoryCanvas cv(W); ScrollTracker t(cv,o); buf.resize(size_t(W)*H*4); int i=0;
    while(fread(buf.data(),1,buf.size(),stdin)==buf.size()){ FrameView f{buf.data(),W,H,W*4}; auto r=t.addFrame(f); if(verbose)fprintf(stderr,"%d %s %s off %d pos %lld\n",i,toString(r.status),toString(r.reason),r.offset,r.position); maskOf(t,i); ++i; }
    auto T=t.finish(); save(out,cv.image(T.top,T.bottom),W,T.bottom-T.top);
    printf("frames %d placed %d still %d skipped %d height %lld filled %lld mismatched %d\n",T.frames,T.placed,T.noMovement,T.skipped,T.bottom-T.top,filled(T),mism(T)); return 0; }
  Img pg=load(a[1]),hd,br; if(strcmp(a[2],"-"))hd=load(a[2]); if(strcmp(a[3],"-"))br=load(a[3]); H=atoi(a[4]); W=pg.w; out=a[6];
  std::vector<int> st; {std::stringstream ss(a[5]); std::string s; while(std::getline(ss,s,','))st.push_back(atoi(s.c_str()));}
  MemoryCanvas cv(W); ScrollTracker t(cv,o); buf.resize(size_t(W)*H*4); int y=0,i=0;
  for(;;){ memcpy(buf.data(),&pg.px[size_t(y)*W*4],buf.size()); if(hd.w)memcpy(buf.data(),hd.px.data(),hd.px.size()); if(br.w)memcpy(&buf[size_t(H-br.h)*W*4],br.px.data(),br.px.size());
    FrameView f{buf.data(),W,H,W*4}; auto r=t.addFrame(f); if(verbose)fprintf(stderr,"y %d %s %s off %d pos %lld\n",y,toString(r.status),toString(r.reason),r.offset,r.position); maskOf(t,i);
    int s=st[size_t(i)%st.size()]; ++i; if(y+H>=pg.h)break; y=std::min(pg.h-H,y+s); }
  auto T=t.finish(); auto im=cv.image(T.top,T.bottom); long long h=T.bottom-T.top; save(out,im,W,h);
  // wrong cells (8x1) against the page, header rows and the last bar rows left out, by quarter of the page
  long long bad=0,all=0; std::vector<long long> by(20,0); for(long long r=hd.h;r<std::min<long long>(h,pg.h)-br.h;++r)for(int c=0;c+8<=W;c+=8){++all; bool d=false; for(int k=0;k<32&&!d;++k) if(k%4!=3&&abs(int(im[size_t(r)*W*4+c*4+k])-int(pg.px[size_t(r)*W*4+c*4+k]))>24)d=true; bad+=d; if(d)++by[size_t(20*r/pg.h)];}
  printf("placed %d still %d skipped %d height %lld of %d filled %lld mismatched %d WRONG %lld of %lld |",T.placed,T.noMovement,T.skipped,h,pg.h,filled(T),mism(T),bad,all); for(auto b:by)printf(" %lld",b); puts("");
}
