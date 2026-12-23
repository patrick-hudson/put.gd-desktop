#include "SpellingLine.h"
#include <QColor>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <vector>

namespace putgd {
namespace {
using Colour=std::array<float,3>;
constexpr int join=5;            // columns without red that one line may have (a letter's stem, a gap between two words)
constexpr int tallest=10;        // rows of a line, on a 200 % screen
constexpr int margin=16;         // rows kept around a strip's edge, so that a line there is seen whole
constexpr int narrowest=10;
constexpr int longestPeriod=32;
constexpr size_t mostRuns=60000; // of red pixels in a window: more is a red picture, not text
constexpr size_t mostLines=4000;
constexpr size_t mostPixels=3000000; // of all lines together: a page of real ones has far fewer
using Stopped=std::function<bool()>;
Colour colour(QRgb p){return {float(qRed(p)),float(qGreen(p)),float(qBlue(p))};}
int redness(QRgb p){return qRed(p)-std::max(qGreen(p),qBlue(p));}
// Red over grey, white or black paper: green and blue are nearly equal. The colored edges of smoothed letters mostly are not.
bool reddish(QRgb p){return redness(p)>40&&std::abs(qGreen(p)-qBlue(p))<=16;}

// A stretch of red that may be a line: its pixels with a row above and one below, and the paper's color in each row.
struct Line {
 int x=0,y=0,width=0,height=0;
 std::vector<QRgb> pixels;std::vector<Colour> paper;
 QRgb at(int column,int row)const{return pixels[size_t(row+1)*width+column];}
};
// A line's color and its strength (0 to 1) in each row and column of one period.
struct Pattern {
 Colour ink{};int period=0,height=0;std::vector<float> strength;
 float at(int phase,int row)const{return row<0||row>=height?0:strength[size_t(row)*period+phase];}
};
struct Fit {float error=1;int phase=0,shift=0;};

// How strongly a line of this color covers the paper in a pixel that shows nothing else, or -1.
float strengthOn(QRgb pixel,const Colour& paper,const Colour& ink) {
 const auto p=colour(pixel);float dot=0,square=0;
 for(int c=0;c<3;++c){const float d=ink[c]-paper[c];dot+=(p[c]-paper[c])*d;square+=d*d;}
 if(square<1)return -1;
 const float a=dot/square;if(a<-0.04f||a>1.06f)return -1;
 for(int c=0;c<3;++c)if(std::abs(p[c]-(paper[c]+a*(ink[c]-paper[c])))>14)return -1;
 return std::clamp(a,0.0f,1.0f);
}
// The strongest line that some color under it could still explain.
float strongest(QRgb pixel,const Colour& ink) {
 const auto p=colour(pixel);float a=1;
 for(int c=0;c<3;++c){if(ink[c]>1)a=std::min(a,p[c]/ink[c]);if(ink[c]<254)a=std::min(a,(255-p[c])/(255-ink[c]));}
 return a;
}
// The line's own color: from the paper through its strongest pixels, as far as a color can go.
bool inkOf(const Line& line,Colour& ink) {
 std::vector<std::pair<int,int>> strong;
 for(int y=0;y<line.height;++y)for(int x=0;x<line.width;++x)if(const auto p=line.at(x,y);reddish(p))strong.push_back({redness(p),y*line.width+x});
 if(strong.size()<8)return false;
 const auto most=std::min<size_t>(strong.size(),std::max<size_t>(8,strong.size()/10));
 std::partial_sort(strong.begin(),strong.begin()+most,strong.end(),std::greater<>());
 std::array<std::vector<float>,3> seen;
 for(size_t i=0;i<most;++i){
  const int x=strong[i].second%line.width,y=strong[i].second/line.width;const auto p=colour(line.at(x,y));const auto& paper=line.paper[y];float reach=1e6f;
  for(int c=0;c<3;++c){const float d=p[c]-paper[c];if(d>1)reach=std::min(reach,(255-paper[c])/d);if(d<-1)reach=std::min(reach,-paper[c]/d);}
  if(reach>4)continue;
  for(int c=0;c<3;++c)seen[c].push_back(std::clamp(paper[c]+reach*(p[c]-paper[c]),0.0f,255.0f));
 }
 if(seen[0].size()<4)return false;
 for(int c=0;c<3;++c){auto& v=seen[c];std::nth_element(v.begin(),v.begin()+v.size()/2,v.end());ink[c]=v[v.size()/2];}
 return ink[0]-std::max(ink[1],ink[2])>=110;
}
// What a pattern leaves unexplained in the part of a line from column a to b: the mean difference where only paper is under
// the line. 1 when too little paper shows, or when it would be stronger than the pixels allow.
struct Seen {std::vector<float> pure,most;}; // per pixel: strengthOn and strongest
Seen look(const Line& line,const Colour& ink) {
 Seen seen;seen.pure.reserve(size_t(line.width)*line.height);seen.most.reserve(size_t(line.width)*line.height);
 for(int y=0;y<line.height;++y)for(int x=0;x<line.width;++x){seen.pure.push_back(strengthOn(line.at(x,y),line.paper[y],ink));seen.most.push_back(strongest(line.at(x,y),ink));}
 return seen;
}
float unexplained(const Line& line,const Seen& seen,const Pattern& pattern,int phase,int shift,int a,int b) {
 float off=0;int pure=0,impossible=0,strong=0,shown=0;
 for(int y=0;y<line.height;++y)for(int x=a;x<b;++x){
  const float t=pattern.at((x-a+phase)%pattern.period,y-shift),p=seen.pure[size_t(y)*line.width+x];
  if(t>0.4f){++strong;shown+=p>=0;}
  if(p>=0){off+=std::min(std::abs(p-t),0.4f);++pure;}
  else impossible+=t>seen.most[size_t(y)*line.width+x]+0.08f;
 }
 const int all=(b-a)*line.height;
 if(pure*10<all*4||impossible*12>all||shown*10<strong*3||strong==0)return 1;
 return off/pure;
}
// The pattern of a line of three periods or more. A straight line, a border, a dash or a letter is none: the line's middle
// has to go up and down, and it may not pause.
bool learn(const Line& line,Pattern& pattern,const Stopped& stopped) {
 Colour ink;if(!inkOf(line,ink))return false;
 const auto seen=look(line,ink);const int a=2,b=line.width-2;float least=1;std::vector<float> values;
 for(int period=4;period<=std::min(longestPeriod,(b-a)/3);++period){
  if(stopped())return false;
  Pattern next{ink,period,line.height,std::vector<float>(size_t(period)*line.height)};
  for(int y=0;y<line.height;++y)for(int phase=0;phase<period;++phase){
   values.clear();int all=0;for(int x=a+phase;x<b;x+=period){++all;if(const float p=seen.pure[size_t(y)*line.width+x];p>=0)values.push_back(p);}
   if(values.empty()||values.size()*8<size_t(all)){
    // Letters everywhere in this place: no more than they allow.
    values.clear();for(int x=a+phase;x<b;x+=period)values.push_back(seen.most[size_t(y)*line.width+x]);
    std::nth_element(values.begin(),values.begin()+values.size()/4,values.end());next.strength[size_t(y)*period+phase]=std::max(0.0f,values[values.size()/4]);
    continue;
   }
   std::nth_element(values.begin(),values.begin()+values.size()/2,values.end());next.strength[size_t(y)*period+phase]=values[values.size()/2];
  }
  const float off=unexplained(line,seen,next,0,0,a,b);
  if(off<least-0.008f){least=off;pattern=std::move(next);}
 }
 if(least>0.05f)return false;
 float top=1e6f,bottom=-1,strongestPart=0;
 for(int phase=0;phase<pattern.period;++phase){
  float sum=0,middle=0;for(int y=0;y<pattern.height;++y){const float t=pattern.at(phase,y);sum+=t;middle+=t*y;strongestPart=std::max(strongestPart,t);}
  if(sum<0.25f)return false;
  middle/=sum;top=std::min(top,middle);bottom=std::max(bottom,middle);
 }
 return bottom-top>=0.7f&&strongestPart>0.6f;
}
Fit match(const Line& line,const Seen& seen,const Pattern& pattern,int a,int b,const Stopped& stopped) {
 Fit best;
 for(const int shift:{0,-1,1}){
  if(stopped())return {};
  for(int phase=0;phase<pattern.period;++phase){
   const float off=unexplained(line,seen,pattern,phase,shift,a,b);
   if(off<best.error)best={off,phase,shift};
   if(best.error<0.015f)return best;
  }
 }
 return best;
}
}

struct SpellingLines::Private {
 int height=0,width=0,top=0,rows=0;   // the window: its first row in the picture, and how many it has
 std::vector<QRgb> window;
 std::vector<Line> lines;size_t pixels=0;
 const QRgb* row(int y)const{return window.data()+size_t(y)*width;}
 // The paper in a row from column a to b: the commonest color that is not red, when a quarter of what is not red has it.
 bool paper(int y,int a,int b,Colour& out,std::vector<QRgb>& values)const {
  values.clear();const auto* p=row(y);for(int x=std::max(0,a);x<std::min(width,b);++x)if(redness(p[x])<8)values.push_back(p[x]|0xff000000u);
  if(values.size()<4)return false;
  std::sort(values.begin(),values.end());size_t most=0;QRgb found=0;
  for(size_t i=0;i<values.size();){size_t k=i;while(k<values.size()&&values[k]==values[i])++k;if(k-i>most){most=k-i;found=values[i];}i=k;}
  const int low=std::min({qRed(found),qGreen(found),qBlue(found)}),high=std::max({qRed(found),qGreen(found),qBlue(found)});
  if(most*4<values.size()||high-low>24)return false;
  out=colour(found);return true;
 }
 void search(int from,int to);
};
SpellingLines::SpellingLines(int height):d(std::make_unique<Private>()){d->height=height;}
SpellingLines::~SpellingLines()=default;

// Looks for lines whose first row is from "from" to "to" (excluded) of the window.
void SpellingLines::Private::search(int from,int to) {
 // Runs of red pixels, joined over small gaps, and runs of neighbouring rows that touch.
 struct Run {int y,a,b,count,parent;};
 std::vector<Run> runs;std::vector<size_t> starts(size_t(rows)+1);
 for(int y=0;y<rows;++y){
  starts[y]=runs.size();const auto* p=row(y);
  for(int x=0;x<width;++x)if(reddish(p[x])){
   if(runs.size()>starts[y]&&x-runs.back().b<=join){runs.back().b=x+1;++runs.back().count;}
   else{if(runs.size()>=mostRuns)return;runs.push_back({y,x,x+1,1,int(runs.size())});}
  }
 }
 starts[rows]=runs.size();if(runs.empty())return;
 const auto root=[&](int i){while(runs[i].parent!=i){runs[i].parent=runs[runs[i].parent].parent;i=runs[i].parent;}return i;};
 for(int y=1;y<rows;++y){
  auto above=starts[y-1];
  for(auto i=starts[y];i<starts[y+1];++i){
   while(above<starts[y]&&runs[above].b+join<runs[i].a)++above;
   for(auto k=above;k<starts[y]&&runs[k].a<=runs[i].b+join;++k){const int u=root(int(i)),v=root(int(k));if(u!=v)runs[std::max(u,v)].parent=std::min(u,v);}
  }
 }
 std::vector<std::pair<int,int>> order;order.reserve(runs.size());
 for(int i=0;i<int(runs.size());++i)order.push_back({root(i),i});
 std::sort(order.begin(),order.end());
 std::vector<QRgb> values;std::vector<int> counts;
 for(size_t i=0;i<order.size();){
  size_t end=i;while(end<order.size()&&order[end].first==order[i].first)++end;
  int a=width,b=0;const int first=runs[order[i].second].y,last=runs[order[end-1].second].y;
  counts.assign(size_t(last-first)+1,0);
  for(size_t k=i;k<end;++k){const auto& run=runs[order[k].second];a=std::min(a,run.a);b=std::max(b,run.b);counts[run.y-first]+=run.count;}
  i=end;
  if(b-a<narrowest)continue;
  // The rows that are red in a fifth of the width or more have to be the line's, next to each other.
  int y0=-1,y1=-1,full=0;for(int y=0;y<int(counts.size());++y)if(counts[y]*5>=b-a){if(y0<0)y0=first+y;y1=first+y;++full;}
  if(y0<from||y0>=to||y1-y0+1>tallest||full!=y1-y0+1||full<2)continue;
  y0=std::max(0,y0-1);y1=std::min(rows-1,y1+1);a=std::max(0,a-2);b=std::min(width,b+2);
  Line line;line.x=a;line.y=top+y0;line.width=b-a;line.height=y1-y0+1;line.paper.resize(line.height);int plain=-1,shown=0;
  for(int y=0;y<line.height;++y){
   if(!paper(y0+y,a-12,b+12,line.paper[y],values)){if(plain>=0)line.paper[y]=line.paper[y-1];continue;}
   // The feet of the letters can hide the paper in the first rows: it is the one below.
   if(plain<0)std::fill_n(line.paper.begin(),y,line.paper[y]);
   plain=y;++shown;
  }
  // Text stands on paper in nearly every row; a red spot in a photo does not.
  if(shown*3<line.height*2)continue;
  pixels+=size_t(line.height+2)*line.width;if(lines.size()>=mostLines||pixels>mostPixels)return;
  line.pixels.reserve(size_t(line.height+2)*line.width);
  for(int y=y0-1;y<=y1+1;++y){const auto* p=row(std::clamp(y,0,rows-1));line.pixels.insert(line.pixels.end(),p+a,p+b);}
  lines.push_back(std::move(line));
 }
}

void SpellingLines::add(const QImage& strip) {
 if(strip.isNull()||strip.depth()!=32||(d->width&&strip.width()!=d->width))return;
 d->width=strip.width();
 // The last rows of the strip before stay, so a line on the edge between two strips is seen whole, once.
 const int kept=std::min(d->rows,2*margin);
 if(kept<d->rows)d->window.erase(d->window.begin(),d->window.begin()+size_t(d->rows-kept)*d->width);
 d->top+=d->rows-kept;d->rows=kept+strip.height();d->window.resize(size_t(d->rows)*d->width);
 for(int y=0;y<strip.height();++y)std::memcpy(d->window.data()+size_t(kept+y)*d->width,strip.constScanLine(y),size_t(d->width)*4);
 d->search(std::max(0,kept-margin),d->top+d->rows>=d->height?d->rows:d->rows-margin);
}

QList<SpellingLines::Patch> SpellingLines::clean(const std::function<bool()>& stopped) {
 QList<Patch> out;auto& lines=d->lines;d->window={};
 bool over=false;const Stopped stop=[&]{return over=over||(stopped&&stopped());};
 std::stable_sort(lines.begin(),lines.end(),[](const Line& a,const Line& b){return a.width>b.width;});
 // Lines of one page look alike: the long ones teach the pattern, the short ones have to fit it.
 std::vector<Pattern> known;int tried=0;
 const auto take=[&](const Line& line,bool learning){
  std::vector<float> strength(size_t(line.width)*line.height);Colour ink{};bool found=false;
  std::vector<Seen> seen; // the line looked at in each pattern's color, once
  const auto fits=[&](int a,int b){
   Fit best;const Pattern* with=nullptr;
   for(size_t i=0;i<known.size();++i){
    const auto& pattern=known[i];if(i==seen.size())seen.push_back(look(line,pattern.ink));
    const auto fit=match(line,seen[i],pattern,a,b,stop);
    if(fit.error<best.error){best=fit;with=&pattern;}
    if(best.error<0.025f)break;
   }
   if(!with||best.error>0.06f)return false;
   ink=with->ink;for(int y=0;y<line.height;++y)for(int x=a;x<b;++x)strength[size_t(y)*line.width+x]=with->at((x-a+best.phase)%with->period,y-best.shift);
   return true;
  };
  found=fits(0,line.width);
  if(!found&&learning&&line.width>=28&&known.size()<6&&tried<24){
   ++tried;Pattern pattern;
   if(learn(line,pattern,stop)){known.push_back(std::move(pattern));found=fits(0,line.width);}
  }
  if(!found&&!known.empty()){
   // Two words next to each other: each has a line of its own, which starts anew.
   const auto red=[&](int x){for(int y=0;y<line.height;++y)if(reddish(line.at(x,y)))return true;return false;};
   for(int x=0;x<line.width&&!over;){
    while(x<line.width&&!red(x))++x;
    int b=x,last=x;while(b<line.width&&b-last<2){if(red(b))last=b;++b;}
    if(last-x>=narrowest)found=fits(x,std::min(line.width,last+1))||found;
    x=std::max(last+1,x+1);
   }
  }
  if(!found)return false;
  QImage pixels(line.width,line.height,QImage::Format_RGB32);if(pixels.isNull())return false;
  const float inkRed=ink[0]-std::max(ink[1],ink[2]);
  for(int y=0;y<line.height;++y){
   auto* to=reinterpret_cast<QRgb*>(pixels.scanLine(y));
   for(int x=0;x<line.width;++x){
    auto& t=strength[size_t(y)*line.width+x];const auto p=line.at(x,y);
    t=std::min(t,strongest(p,ink));
    // A line may end anywhere in its pattern.
    if(x<4||x>=line.width-4)t=std::min(t,std::max(0,redness(p))/inkRed+0.04f);
    if(t<0.012f){t=0;to[x]=p|0xff000000u;continue;}
    const auto from=colour(p);std::array<int,3> under;const float rest=std::max(0.05f,1-t);
    for(int c=0;c<3;++c)under[c]=int(std::lround(std::clamp((from[c]-t*ink[c])/rest,0.0f,255.0f)));
    to[x]=qRgb(under[0],under[1],under[2]);
   }
  }
  // Where the line is nearly solid nothing shows through: between the nearest pixels above and below.
  constexpr float solid=0.86f;
  for(int x=0;x<line.width;++x)for(int y=0;y<line.height;++y){
   if(strength[size_t(y)*line.width+x]<=solid)continue;
   int end=y;while(end<line.height&&strength[size_t(end)*line.width+x]>solid)++end;
   const auto a=colour(y>0?pixels.pixel(x,y-1):line.at(x,-1)),b=colour(end<line.height?pixels.pixel(x,end):line.at(x,line.height));
   for(int k=y;k<end;++k){
    const float f=float(k-y+1)/float(end-y+1);
    reinterpret_cast<QRgb*>(pixels.scanLine(k))[x]=qRgb(int(a[0]+f*(b[0]-a[0])),int(a[1]+f*(b[1]-a[1])),int(a[2]+f*(b[2]-a[2])));
   }
   y=end;
  }
  out.append({QPoint(line.x,line.y),std::move(pixels)});
  return true;
 };
 std::vector<std::pair<const Line*,size_t>> left; // with how many patterns were known then
 for(const auto& line:lines){if(stop())return {};if(!take(line,true))left.push_back({&line,known.size()});}
 // A long line of two words may teach nothing, and still fit what a shorter one taught later.
 for(const auto& [line,then]:left)if(then<known.size()){if(stop())return {};take(*line,false);}
 return over?QList<Patch>():out;
}
}
