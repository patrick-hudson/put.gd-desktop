#include "CoverEdge.h"
#include <QHash>
#include <algorithm>
#include <cstdlib>
#include <optional>
namespace putgd::editor::quickRedact {
namespace {
int apart(QRgb a,QRgb b){return std::max({std::abs(qRed(a)-qRed(b)),std::abs(qGreen(a)-qGreen(b)),std::abs(qBlue(a)-qBlue(b))});}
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
 const QRect area=QRect(QPoint(mark.left(),qMin(from,middle)),QPoint(mark.right(),qMax(from,middle))).intersected(image.rect());
 if(area.isEmpty()||area.height()!=std::abs(from-middle)+1)return 0;
 const auto band=image.copy(area).convertToFormat(QImage::Format_ARGB32);
 const int width=band.width(),rows=band.height(),first=std::abs(out-from),inside=std::abs(edge-from);
 const auto row=[&](int k){return reinterpret_cast<const QRgb*>(band.constScanLine(dir<0?k:rows-1-k));};
 for(int k=0;k<rows;++k)if(std::any_of(row(k),row(k)+width,[](QRgb pixel){return qAlpha(pixel)!=255;}))return 0;
 // The match's own background and contrast: a blank row is that color all the way. A line of another shade, an
 // underline or a black line beside faint text can't pass for one.
 QHash<QRgb,int> colors;QRgb paper=0;int most=0,contrast=0;
 for(int k=inside;k<rows;++k)for(int x=0;x<width;++x)if(const int n=++colors[row(k)[x]];n>most){most=n;paper=row(k)[x];}
 for(auto color=colors.cbegin();color!=colors.cend();++color)contrast=qMax(contrast,apart(color.key(),paper));
 const int faint=std::clamp(contrast*8/100,4,12);
 // An accent or the dot of an "i" stands closer to its letter than an eighth of the box, an underscore than a quarter.
 const int gap=dir<0?qMax(3,(box.height()+7)/8):qMax(4,(box.height()+3)/4);
 for(int k=0,blank=0;k<rows;++k){
  blank=std::all_of(row(k),row(k)+width,[&](QRgb pixel){return apart(pixel,paper)<=faint;})?blank+1:0;
  if(blank==gap)return qMax(0,qMin(k-gap+1,inside)-first);
 }
 return 0;
}
}
QRect clearOfLines(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others){
 if(image.isNull()||others.isEmpty())return mark;
 const int above=spare(image,mark,box,others,-1),below=spare(image,mark,box,others,1);
 return mark.adjusted(0,above,0,-below);
}
}
