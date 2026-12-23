#include "CoverEdge.h"
#include <QHash>
#include <algorithm>
#include <cstdlib>
namespace putgd::editor::quickRedact {
namespace {
int apart(QRgb a,QRgb b){return std::max({std::abs(qRed(a)-qRed(b)),std::abs(qGreen(a)-qGreen(b)),std::abs(qBlue(a)-qBlue(b))});}
}
QRect clearOfLineAbove(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others){
 // The rows from the one above the mark to the middle of the words.
 const int first=mark.top()-1,edge=box.top(),middle=box.center().y();
 const bool line=std::any_of(others.cbegin(),others.cend(),[&](const QRect& other){
  return other.center().y()<first&&other.bottom()>=edge-box.height()&&other.right()>=mark.left()&&other.left()<=mark.right();});
 const QRect area=QRect(QPoint(mark.left(),first),QPoint(mark.right(),middle)).intersected(image.rect()),words=box.intersected(area);
 if(!line||words.isEmpty()||area.top()!=first||area.bottom()!=middle)return mark;
 const auto part=image.copy(area).convertToFormat(QImage::Format_ARGB32);
 const auto row=[&](int y){return reinterpret_cast<const QRgb*>(part.constScanLine(y-first))-area.left();};
 for(int y=first;y<=middle;++y)if(std::any_of(row(y)+area.left(),row(y)+area.right()+1,[](QRgb pixel){return qAlpha(pixel)!=255;}))return mark;
 // Ink is what differs from the words' own background, measured by the words' own contrast: faint text beside a black
 // line, an underline or a shaded row count too.
 QHash<QRgb,int> colors;QRgb paper=0;int most=0,contrast=0;
 for(int y=edge;y<=middle;++y)for(int x=words.left();x<=words.right();++x)if(const int n=++colors[row(y)[x]];n>most){most=n;paper=row(y)[x];}
 for(auto color=colors.cbegin();color!=colors.cend();++color)contrast=qMax(contrast,apart(color.key(),paper));
 const int faint=std::clamp(contrast*8/100,4,12);
 const auto ink=[&](int x,int y){return x>=area.left()&&x<=area.right()&&apart(row(y)[x],paper)>faint;};
 // The empty rows right above the words.
 int top=edge;
 const auto blank=[&](int y){for(int x=area.left();x<=area.right();++x)if(ink(x,y))return false;return true;};
 while(top>mark.top()&&blank(top-1))--top;
 if(edge-top<qMax(3,(box.height()+7)/8))return mark;
 // Above them, only strokes that come down from outside the mark without a break, and don't widen.
 for(int y=mark.top();y<top;++y)for(int x=area.left();x<=area.right();++x)if(ink(x,y)&&!ink(x-1,y-1)&&!ink(x,y-1)&&!ink(x+1,y-1))return mark;
 mark.setTop(top);return mark;
}
}
