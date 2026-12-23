#include "CoverEdge.h"
#include <algorithm>
#include <cstdlib>
#include <optional>
namespace putgd::editor::quickRedact {
namespace {
// How many rows the mark can give up above (dir -1) or below (dir 1) its words.
int spare(const QImage& image,const QRect& mark,const QRect& box,const QList<QRect>& others,int dir){
 const int out=dir<0?mark.top():mark.bottom(),edge=dir<0?box.top():box.bottom();
 std::optional<QRect> line;
 for(const auto& other:others){
  const int y=other.center().y();
  if(other.isEmpty()||other.right()<mark.left()||other.left()>mark.right()||(y-edge)*dir<=0)continue;
  if(!line||(line->center().y()-y)*dir>0)line=other;
 }
 if(!line)return 0;
 const int from=line->center().y();
 if((from-out)*dir<=0||((dir<0?line->bottom():line->top())-out)*dir>box.height())return 0;
 // Rows are counted from the middle of the other line (0) towards the middle of the match.
 const int middle=box.center().y();
 const QRect area=QRect(QPoint(mark.left()-box.height(),qMin(from,middle)),QPoint(mark.right()+box.height(),qMax(from,middle))).intersected(image.rect());
 if(area.isEmpty()||!area.contains(QPoint(area.left(),from))||!area.contains(QPoint(area.left(),middle)))return 0;
 const auto band=image.copy(area).convertToFormat(QImage::Format_ARGB32);
 const int width=band.width(),rows=band.height();
 const auto row=[&](int k){return reinterpret_cast<const QRgb*>(band.constScanLine(dir<0?k:rows-1-k));};
 const int left=qMax(0,mark.left()-area.left()),right=qMin(width-1,mark.right()-area.left());
 if(left>right)return 0;
 // How far apart the colors of each row are, over the mark's width.
 QList<int> spread(rows,0);int contrast=0;
 for(int k=0;k<rows;++k){
  const auto* pixels=row(k);int low[3]{255,255,255},high[3]{0,0,0};
  for(int x=0;x<width;++x){
   if(qAlpha(pixels[x])!=255)return 0;
   if(x<left||x>right)continue;
   const int value[3]{qRed(pixels[x]),qGreen(pixels[x]),qBlue(pixels[x])};
   for(int c=0;c<3;++c){low[c]=qMin(low[c],value[c]);high[c]=qMax(high[c],value[c]);}
  }
  for(int c=0;c<3;++c)spread[k]=qMax(spread[k],high[c]-low[c]);
  contrast=qMax(contrast,spread[k]);
 }
 // A faint anti-aliased edge is still a blank row, by the measure the mark's sides use.
 const int faint=std::clamp(contrast*8/100,4,24);
 const int blank=int(std::find_if(spread.cbegin(),spread.cend(),[&](int s){return s<=faint;})-spread.cbegin());
 const int first=std::abs(out-from),end=qMin(blank,std::abs(edge-from));
 if(blank>=rows||end<=first)return 0;
 // The ink of every row, against the blank row's color.
 const QRgb paper=row(blank)[left];
 QList<bool> ink(rows*width,false),seen(rows*width,false);
 for(int k=0;k<rows;++k){
  const auto* pixels=row(k);
  for(int x=0;x<width;++x)ink[k*width+x]=std::max({std::abs(qRed(pixels[x])-qRed(paper)),std::abs(qGreen(pixels[x])-qGreen(paper)),std::abs(qBlue(pixels[x])-qBlue(paper))})>faint;
 }
 // Takes one connected piece of ink before the blank row, and returns the box around it.
 const auto piece=[&](int x,int k){
  QRect around(x,k,1,1);QList<QPoint> todo{{x,k}};seen[k*width+x]=true;
  while(!todo.isEmpty()){
   const QPoint at=todo.takeLast();around=around.united(QRect(at,QSize(1,1)));
   for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
    const int nx=at.x()+dx,ny=at.y()+dy;
    if(nx<0||nx>=width||ny<0||ny>=blank||seen.at(ny*width+nx)||!ink.at(ny*width+nx))continue;
    seen[ny*width+nx]=true;todo.append({nx,ny});
   }
  }
  return around;
 };
 // Ink that runs on past the mark is the other line's.
 for(int x=0;x<width;++x)if(ink.at((first-1)*width+x)&&!seen.at((first-1)*width+x))piece(x,first-1);
 for(int k=first;k<end;++k)for(int x=left;x<=right;++x){
  if(!ink.at(k*width+x)||seen.at(k*width+x))continue;
  const QRect dot=piece(x,k);
  // Blank rows between the piece and the next ink in its columns, on the other line's side and on the match's.
  const auto gap=[&](int start,int step){
   for(int y=start,n=0;y>=0&&y<rows;y+=step,++n)for(int c=dot.left();c<=dot.right();++c)if(ink.at(y*width+c))return n;
   return -1;
  };
  const int theirs=gap(dot.top()-1,-1),ours=gap(dot.bottom()+1,1);
  if(dot.width()>2*dot.height()||theirs<0||theirs>2*dot.height()||(ours>=0&&ours<=theirs))return 0;
 }
 return end-first;
}
}
QRect clearOfLines(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others){
 if(image.isNull()||others.isEmpty())return mark;
 const int above=spare(image,mark,box,others,-1),below=spare(image,mark,box,others,1);
 return mark.adjusted(0,above,0,-below);
}
}
