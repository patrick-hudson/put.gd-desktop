#include "Words.h"
#include "core/TextJobProtocol.h"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <array>
#include <numeric>
#include <cmath>
#include <iterator>
#include <limits>

namespace putgd::ocr {
namespace {
QRect toSource(const QRect& r,const Band& band,double scale,int border,int width,int height){
 const int left=int(std::floor((r.left()-border)/scale)),top=int(std::floor((r.top()-border)/scale))+band.top;
 const int right=int(std::ceil((r.left()+r.width()-border)/scale)),bottom=int(std::ceil((r.top()+r.height()-border)/scale))+band.top;
 return QRect(QPoint(std::clamp(left,0,width-1),std::clamp(top,0,height-1)),QPoint(std::clamp(right-1,0,width-1),std::clamp(bottom-1,0,height-1)));
}
double overlap(const QRect& a,const QRect& b){
 const auto i=a.intersected(b);if(i.isEmpty())return 0;
 const double smaller=std::min(double(a.width())*a.height(),double(b.width())*b.height());
 return smaller>0?double(i.width())*i.height()/smaller:0;
}
qint64 area(const QRect& r){return r.isEmpty()?0:qint64(r.width())*r.height();}
bool codeSymbol(char32_t c){
 static const char32_t symbols[]=U"{}()[]<>;:=+-*/\\|&!?#$%^~@,.'\"`_";
 for(const auto s:symbols)if(s&&s==c)return true;
 return false;
}
// Currency symbols (€, £, ¥, ₹, ₩, ₽, ¢, …) and common amount/section/degree
// signs that stand alone or wrapped in punctuation on prices, invoices and
// statements (#3778). Kept only at symbolConfidence so icon specks stay out.
bool amountSign(char32_t c){
 return QChar::category(c)==QChar::Symbol_Currency||c==U'§'||c==U'°'||c==U'‰';
}
}
int mergeBand(Recognition& job,const BandText& band,const Band& placement,const Band* previous,int previousFirstWord,
               double scale,int border,int bandIndex,int imageWidth,int imageHeight){
 const int lineBase=int(job.lines.size());
 // A band's first block continues the block the previous band ended in: a
 // band boundary is not a paragraph break.
 const int blockBase=job.lines.isEmpty()?0:job.lines.last().block;
 for(const auto& line:band.lines)job.lines.append({toSource(line.rect,placement,scale,border,imageWidth,imageHeight),blockBase+line.block,bandIndex,line.rightToLeft});
 const bool seam=placement.seamAbove&&previous;
 if(seam){
  // The previous band was cut at its limit: its words on the cut edge are partial.
  for(int i=previousFirstWord;i<job.words.size();++i)if(job.words[i].rect.bottom()>=previous->bottom-1)job.words[i].text.clear();
 }
 const int firstNew=int(job.words.size());
 // First the duplicates: a word this band shares with the previous one stays
 // once, in the earlier band's place, and the line it sits on in this band
 // becomes that earlier line, so the rest of the physical line joins it.
 // Each word of a joined line keeps its place in Tesseract's logical order
 // (seamOrder: its index in this band's sequence), never its x, so a
 // right-to-left or mixed line is not reversed.
 QList<Word> incoming;QList<int> bandLines;QHash<int,int> sameLine;
 for(int k=0;k<band.words.size();++k){
  const auto& item=band.words[k];
  Word word;word.text=textjob::sanitizeText(item.text).trimmed();
  if(word.text.isEmpty())continue;
  word.rect=toSource(item.rect,placement,scale,border,imageWidth,imageHeight);
  // Symbols only while their cleaned text spells the cleaned word: a direction
  // mark Tesseract puts in a word's text but in no character, or one the filter
  // removes, changes no length that counts.
  if(item.symbols.size()==item.characters.size()&&!item.symbols.isEmpty()){
   QString spelled;QList<Symbol> symbols;
   for(int c=0;c<item.symbols.size();++c){
    auto symbol=item.symbols[c];const auto clean=textjob::sanitizeText(item.characters[c]);
    symbol.length=int(clean.size());spelled+=clean;symbol.rect=toSource(symbol.rect,placement,scale,border,imageWidth,imageHeight);
    if(symbol.length>0)symbols.append(symbol);
   }
   if(spelled==word.text)word.symbols=std::move(symbols);
  }
  word.confidence=item.confidence;word.line=lineBase+item.line;word.seamOrder=k;
  if(seam){
   if(word.rect.top()<=placement.top+1)continue;
   bool duplicate=false;
   if(word.rect.top()<previous->bottom){
    for(int i=previousFirstWord;i<firstNew;++i){
     auto& earlier=job.words[i];if(earlier.text.isEmpty()||overlap(earlier.rect,word.rect)<=0.5)continue;
     duplicate=true;
     // The joined line takes this band's order, and so its direction too.
     if(!sameLine.contains(item.line)){sameLine.insert(item.line,earlier.line);job.lines[earlier.line].rightToLeft=band.lines.value(item.line).rightToLeft;}
     earlier.seamOrder=k;
     if(word.confidence>earlier.confidence){earlier.text=word.text;earlier.rect=word.rect;earlier.confidence=word.confidence;earlier.symbols=word.symbols;}
     break;
    }
   }
   if(duplicate)continue;
  }
  incoming.append(std::move(word));bandLines.append(item.line);
 }
 for(int i=0;i<incoming.size();++i){
  auto& word=incoming[i];
  if(sameLine.contains(bandLines[i]))word.line=sameLine.value(bandLines[i]);
  word.lineHeight=job.lines.value(word.line).rect.height();
  job.words.append(std::move(word));
 }
 int removed=0;for(int i=previousFirstWord;i<firstNew;++i)if(job.words[i].text.isEmpty())++removed;
 job.words.erase(std::remove_if(job.words.begin()+std::min<qsizetype>(previousFirstWord,job.words.size()),job.words.end(),[](const Word& w){return w.text.isEmpty();}),job.words.end());
 if(!sameLine.isEmpty()){
  QSet<int> joined;for(const auto line:sameLine)joined.insert(line);
  // An earlier word with no partner in this band sits beside its neighbours:
  // just before the next earlier word that has one, or after the last.
  const int start=std::min<int>(previousFirstWord,int(job.words.size()));
  for(int i=start;i<job.words.size();++i){
   auto& w=job.words[i];
   if(!joined.contains(w.line)||w.seamOrder>=0||i>=firstNew-removed)continue;
   double order=-1;bool found=false;
   for(int j=i+1;j<firstNew-removed&&!found;++j)if(job.words[j].line==w.line&&job.words[j].seamOrder>=0){order=job.words[j].seamOrder-0.5;found=true;}
   for(int j=i-1;j>=start&&!found;--j)if(job.words[j].line==w.line&&job.words[j].seamOrder>=0){order=job.words[j].seamOrder+0.5;found=true;}
   w.seamOrder=order;
  }
  // Each line's words together, lines in the order they first appear, and
  // the words of a joined line in the engine's logical order.
  QHash<int,int> firstSeen;
  for(int i=start;i<job.words.size();++i)if(!firstSeen.contains(job.words[i].line))firstSeen.insert(job.words[i].line,i);
  std::stable_sort(job.words.begin()+start,job.words.end(),[&](const Word& a,const Word& b){
   if(a.line!=b.line)return firstSeen.value(a.line)<firstSeen.value(b.line);
   return joined.contains(a.line)&&a.seamOrder<b.seamOrder;
  });
 }
 for(int i=std::min<int>(previousFirstWord,int(job.words.size()));i<job.words.size();++i)job.words[i].seamOrder=-1;
 return firstNew-removed;
}
void joinUrls(Recognition& job){
 static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]{1,15}:$")),url(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]{1,15}://"));
 // An address split at a dot of its domain: "corpus@example. invalid".
 static const QRegularExpression address(QStringLiteral("^[\\w.+%-]+@[\\w-]+(\\.[\\w-]+)*\\.$"));
 static const QString joints=QStringLiteral("./?=&#-_");
 QList<Word> out;out.reserve(job.words.size());
 for(auto& word:job.words){
  if(!out.isEmpty()){
   auto& last=out.last();
   const int gap=word.rect.left()-(last.rect.right()+1);
   const bool sameLine=last.line==word.line&&gap>=0&&gap<std::max(2,last.lineHeight/2);
   const bool start=scheme.match(last.text).hasMatch()&&word.text.startsWith(QLatin1String("//"));
   const QChar next=word.text.isEmpty()?QChar():word.text.front();
   const bool continues=url.match(last.text).hasMatch()&&!last.text.isEmpty();
   const bool more=continues&&((joints.contains(last.text.back())&&(next.isDigit()||next.isLower()))||QStringLiteral("/?#&=").contains(next));
   const bool domain=address.match(last.text).hasMatch()&&(next.isDigit()||next.isLower());
   if(sameLine&&(start||more||domain)){
    // Spelled by both words' symbols, or by none when either has none.
    if(!last.symbols.isEmpty()&&!word.symbols.isEmpty())last.symbols+=word.symbols;else last.symbols.clear();
    last.text+=word.text;last.rect=last.rect.united(word.rect);last.confidence=std::min(last.confidence,word.confidence);
    continue;
   }
  }
  out.append(std::move(word));
 }
 job.words=std::move(out);
}
void placeEmoji(Recognition& job,const QList<EmojiHit>& hits){
 // Each line's box as recognition left it (an emoji's own line: its first
 // glyph's): an emoji placed on a line does not move it into the next one's
 // way, or across into another column's. Across, an emoji's own line reaches
 // as far as its emoji, so a row of them stays one; a line of text does so
 // only when no line is near as recognition left it.
 QList<QRect> fixed;QList<bool> own;
 for(const auto& line:std::as_const(job.lines)){fixed.append(line.rect);own.append(false);}
 for(const auto& hit:hits){
  const QRect glyph=hit.rect;
  // Lines that hold words: a band seam leaves a second, empty box for a line
  // whose words joined the band above, and an emoji does not go there.
  QSet<int> worded;for(const auto& w:std::as_const(job.words))worded.insert(w.line);
  // The characters the glyph covers leave their words.
  for(int i=0;i<job.words.size();){
   const auto word=job.words[i];
   if(word.emoji||!word.rect.intersects(glyph)){++i;continue;}
   if(word.symbols.isEmpty()){
    if(area(word.rect.intersected(glyph))*2>=area(word.rect))job.words.removeAt(i);else ++i;
    continue;
   }
   QList<Word> pieces;Word piece;int at=0;bool covered=false;
   const auto flush=[&]{if(!piece.symbols.isEmpty()){pieces.append(piece);}piece=Word{};};
   for(const auto& symbol:word.symbols){
    const auto text=word.text.mid(at,symbol.length);at+=symbol.length;
    if(area(symbol.rect.intersected(glyph))*5>=area(symbol.rect)*2){covered=true;flush();continue;}
    // A piece is as sure as its own characters: the word's confidence counted
    // the junk the emoji was read as.
    if(piece.symbols.isEmpty()){piece=word;piece.text.clear();piece.symbols.clear();piece.rect=symbol.rect;piece.confidence=symbol.confidence;piece.attach=word.attach&&pieces.isEmpty();}
    piece.text+=text;piece.symbols.append(symbol);piece.rect=piece.rect.united(symbol.rect);piece.confidence=std::min(piece.confidence,symbol.confidence);
   }
   flush();
   if(!covered){++i;continue;}
   job.words.removeAt(i);
   for(int k=0;k<pieces.size();++k)job.words.insert(i+k,pieces[k]);
   i+=int(pieces.size());
  }
  // The line it belongs to: one it shares at least 40% of its height with,
  // the nearest across, within three glyph widths.
  int line=-1;qint64 nearest=std::numeric_limits<qint64>::max();int bestOverlap=0;
  for(int pass=0;pass<2&&line<0;++pass)for(int l=0;l<job.lines.size();++l){
   if(!worded.contains(l))continue;
   const auto& r=fixed[l];const auto& reach=pass==0&&!own[l]?r:job.lines[l].rect;
   const int overlap=std::min(r.bottom(),glyph.bottom())-std::max(r.top(),glyph.top())+1;
   if(overlap*5<2*std::min(r.height(),glyph.height()))continue;
   const qint64 across=std::max({0,reach.left()-glyph.right()-1,glyph.left()-reach.right()-1});
   if(across>3*qint64(glyph.width()))continue;
   if(across<nearest||(across==nearest&&overlap>bestOverlap)){line=l;nearest=across;bestOverlap=overlap;}
  }
  if(line<0){
   // A line of its own, after the last line above it in its column (or the
   // last above it at all), in that line's block.
   int after=-1;
   for(int pass=0;pass<2&&after<0;++pass)for(int l=0;l<job.lines.size();++l){
    const auto& r=fixed[l];
    const bool column=r.left()<=glyph.right()&&glyph.left()<=r.right();
    if((pass==0&&!column)||r.center().y()>glyph.center().y())continue;
    if(after<0||r.bottom()>=fixed[after].bottom())after=l;
   }
   line=after+1;
   const int block=after>=0?job.lines[after].block:(job.lines.isEmpty()?0:job.lines.first().block);
   job.lines.insert(line,Line{glyph,block,after>=0?job.lines[after].band:0,false});fixed.insert(line,glyph);own.insert(line,true);
   for(auto& w:job.words)if(w.line>=line)++w.line;
  }else job.lines[line].rect=job.lines[line].rect.united(glyph);
  // Its place among the line's words, in the line's own direction.
  int first=0;while(first<job.words.size()&&job.words[first].line<line)++first;
  int end=first;while(end<job.words.size()&&job.words[end].line==line)++end;
  // Its place in Tesseract's order. Between two words that are next to each
  // other in that order, it goes between them. Otherwise it is at the edge of
  // a run of the other direction (a left-to-right run inside a right-to-left
  // paragraph, or the reverse) and reads in the paragraph's direction: after
  // the whole run of the word it follows in that direction, or first on the
  // line when no word comes before it.
  const bool rightToLeft=job.lines[line].rightToLeft;int at=first;
  // The words beside it on the page that decide the joins with the word before
  // it and the word after it in that order: at a run's edge those are the run's
  // nearest word and the word on the other side, not the run's far end.
  int touchBefore=-1,touchAfter=-1;
  {
   const int middle=glyph.center().x();int left=-1,right=-1;
   for(int i=first;i<end;++i){
    const int x=job.words[i].rect.center().x();
    if(x<middle&&(left<0||x>job.words[left].rect.center().x()))left=i;
    if(x>=middle&&(right<0||x<job.words[right].rect.center().x()))right=i;
   }
   if(left>=0&&right>=0&&std::abs(left-right)==1){at=std::max(left,right);touchBefore=std::min(left,right);touchAfter=at;}
   else if(const int before=rightToLeft?right:left;before>=0){
    // The run of the other direction it ends: words onward in Tesseract's
    // order that step across the page against the paragraph.
    int last=before;
    const auto against=[&](int a,int b){return rightToLeft?job.words[b].rect.center().x()>job.words[a].rect.center().x():job.words[b].rect.center().x()<job.words[a].rect.center().x();};
    while(last+1<end&&against(last,last+1))++last;
    at=last+1;touchBefore=before;touchAfter=rightToLeft?left:right;
   }else touchAfter=rightToLeft?left:right;
  }
  Word emoji;emoji.text=hit.text;emoji.rect=glyph;emoji.line=line;emoji.lineHeight=job.lines[line].rect.height();emoji.emoji=true;
  emoji.confidence=float(std::clamp(100*(1-5*hit.distance),1.0,99.0));
  // Almost no gap to a neighbour, under a quarter of the glyph's height: no space
  // between them. Measured on rendered lines: a glued emoji's gap was a median
  // 0.15 of its height, and one after a space 0.25 or more but for 1 in 248.
  const auto gap=[&](const QRect& word){return std::max(word.left()-glyph.right()-1,glyph.left()-word.right()-1);};
  const auto tight=[&](int word){return word>=0&&4*gap(job.words[word].rect)<glyph.height();};
  emoji.attach=at>first&&tight(touchBefore);
  // The word after it now follows the emoji, whatever it joined before.
  if(at<end)job.words[at].attach=tight(touchAfter);
  job.words.insert(at,emoji);
 }
}
void applyCopyFilter(Recognition& job,const GreyView& source,const CopyFilter& filter){
 for(auto& word:job.words){
  word.kept=true;
  // An emoji the colour plane named is copied whatever Tesseract would make of its pixels.
  if(word.emoji)continue;
  if(word.lineHeight<filter.minimumLineHeight){word.kept=false;continue;}
  const auto points=word.text.toUcs4();
  if(points.size()<=2&&word.confidence<filter.confidence){word.kept=false;continue;}
  if(points.size()==1&&!QChar::isLetterOrNumber(points[0])&&(!(codeSymbol(points[0])||amountSign(points[0]))||word.confidence<filter.symbolConfidence)){word.kept=false;continue;}
  bool alphanumeric=false,foreign=false,signedAmount=false;
  for(const auto c:points){
   if(QChar::isLetterOrNumber(c))alphanumeric=true;
   else if(codeSymbol(c)){}
   else if(amountSign(c))signedAmount=true;
   else foreign=true;
  }
  if(!alphanumeric&&(foreign||(signedAmount&&word.confidence<filter.symbolConfidence))){word.kept=false;continue;}
  // Contrast against the word's own background: the median of its box.
  const QRect r=word.rect.intersected(QRect(0,0,source.width,source.height));
  if(r.isEmpty()){word.kept=false;continue;}
  std::array<int,256> histogram{};
  for(int y=r.top();y<=r.bottom();++y){const auto* row=source.row(y);for(int x=r.left();x<=r.right();++x)++histogram[row[x]];}
  const qint64 area=qint64(r.width())*r.height();qint64 seen=0;int background=0;
  for(int i=0;i<256;++i){seen+=histogram[i];if(seen*2>=area){background=i;break;}}
  qint64 strong=0;for(int i=0;i<256;++i)if(std::abs(i-background)>=filter.contrast)strong+=histogram[i];
  if(strong<std::max<qint64>(3,area/200))word.kept=false;
 }
 // #2940: a line whose letters are under the minimum height isn't copied either. An engine's box can have a margin:
 // PaddleOCR gives letters 3 px high a box of 6 to 11 px. When in doubt a line is kept, so only low boxes with Latin
 // letters or digits are measured: other scripts have letters of flat strokes with rows between them.
 QHash<int,QList<Word*>> lines;
 for(auto& word:job.words)if(word.kept&&!word.emoji)lines[word.line].append(&word);
 const QRect picture(0,0,source.width,source.height);
 for(const auto& words:std::as_const(lines)){
  QRect box;bool latin=false;
  for(const auto* word:words){box=box.united(word->rect.intersected(picture));for(const auto c:word->text.toUcs4())latin|=c<0x250&&(QChar::isLetter(c)||QChar::isDigit(c));}
  if(!latin||box.height()>3*filter.minimumLineHeight)continue;
  // A tight box around such letters holds more of their grey edges than background, so the background is measured with
  // some space above and below. That shade counts only when it is far from the box's own: a field or a button has its
  // own background, and a bar around it in nearly the same shade would take contrast from pale text.
  std::array<qint64,256> inside{},around{};
  const auto count=[&](const QRect& r,std::array<qint64,256>& shades){for(int y=r.top();y<=r.bottom();++y){const auto* row=source.row(y);for(int x=r.left();x<=r.right();++x)++shades[row[x]];}};
  for(const auto* word:words){
   const QRect r=word->rect.intersected(picture);
   count(r,inside);count(r.adjusted(0,-filter.minimumLineHeight,0,filter.minimumLineHeight).intersected(picture),around);
  }
  const auto median=[](const std::array<qint64,256>& shades){
   const qint64 all=std::accumulate(shades.begin(),shades.end(),qint64(0));qint64 seen=0;
   for(int i=0;i<256;++i){seen+=shades[i];if(seen*2>=all)return i;}
   return 0;
  };
  int background=median(inside);if(const int outer=median(around);std::abs(outer-background)>=filter.contrast)background=outer;
  // The height is the longest run of rows with ink, because a box can also hold the edge of the next line.
  int height=0,run=0;
  for(int y=box.top();y<=box.bottom();++y){
   const auto* row=source.row(y);bool inked=false;
   for(const auto* word:words){
    const QRect r=word->rect.intersected(picture);
    if(y>=r.top()&&y<=r.bottom())for(int x=r.left();!inked&&x<=r.right();++x)inked=std::abs(row[x]-background)>=filter.contrast;
   }
   run=inked?run+1:0;height=std::max(height,run);
  }
  if(height<filter.minimumLineHeight)for(auto* word:words)word->kept=false;
 }
}
Recognition inPanelOrder(const Recognition& job,const QList<QRect>& panels,const GreyView& image){
 if(panels.size()<2)return job;
 QList<QList<int>> parts(panels.size());
 for(int i=0;i<job.words.size();++i){
  const QPoint centre=job.words[i].rect.center();int panel=0;qint64 nearest=-1;
  for(int p=0;p<panels.size();++p){
   const auto& r=panels[p];
   const qint64 dx=std::max({0,r.left()-centre.x(),centre.x()-r.right()}),dy=std::max({0,r.top()-centre.y(),centre.y()-r.bottom()});
   if(nearest<0||dx*dx+dy*dy<nearest){nearest=dx*dx+dy*dy;panel=p;}
  }
  parts[panel].append(i);
 }
 // A table with wide gaps looks like columns too, and is read across: two panels stay together when three in four
 // lines of the shorter one share a row with the other and one of them typically holds one or two words a line
 // (a size, a date, a name). With more words in every column the words alone look like text set in columns, but the
 // picture can tell (#3020): horizontal lines or shaded rows between the rows (including multi-line cells, which are
 // then ordered row by row, cell by cell so a cell's lines stay together), or a shaded or booktabs-ruled header
 // framing aligned body rows across an unbroken gap.
 struct Row { int top=0,bottom=0,words=0; };
 QList<QList<Row>> rows(panels.size());QList<int> typical(panels.size(),0),whole(panels.size());
 QList<int> minLeft(panels.size(),std::numeric_limits<int>::max()),maxRight(panels.size(),0);
 for(int p=0;p<panels.size();++p){
  whole[p]=p;int line=-1;
  for(const int i:std::as_const(parts[p])){
   const auto& w=job.words[i];if(!w.kept)continue;
   if(w.line!=line)rows[p].append({w.rect.top(),w.rect.bottom(),0});
   auto& row=rows[p].last();row.top=std::min(row.top,w.rect.top());row.bottom=std::max(row.bottom,w.rect.bottom());++row.words;line=w.line;
   minLeft[p]=std::min(minLeft[p],w.rect.left());maxRight[p]=std::max(maxRight[p],w.rect.right()+1);
  }
  QList<int> counts;for(const auto& row:std::as_const(rows[p]))counts.append(row.words);
  if(!counts.isEmpty()){std::nth_element(counts.begin(),counts.begin()+counts.size()/2,counts.end());typical[p]=counts[counts.size()/2];}
 }
 // Two close columns in one panel are two entries of the same visual row.
 const auto visualRows=[](QList<Row> list){
  std::sort(list.begin(),list.end(),[](const Row& x,const Row& y){return x.top<y.top;});
  QList<Row> out;
  for(const auto& row:std::as_const(list)){
   if(!out.isEmpty()&&row.top+row.bottom<=2*out.last().bottom){
    out.last().bottom=std::max(out.last().bottom,row.bottom);
    out.last().words+=row.words;
   }else out.append(row);
  }
  return out;
 };
 // Horizontal and vertical kept-word spans of one panel or a group of panels.
 const auto xSpan=[&](int p)->std::pair<int,int>{
  return minLeft[p]<maxRight[p]?std::pair(minLeft[p],maxRight[p]):std::pair(panels[p].left(),panels[p].right()+1);
 };
 const auto ySpan=[&](int p)->std::pair<int,int>{
  if(rows[p].isEmpty())return {panels[p].top(),panels[p].bottom()};
  int top=rows[p].first().top,bottom=rows[p].first().bottom;
  for(const auto& r:std::as_const(rows[p])){top=std::min(top,r.top);bottom=std::max(bottom,r.bottom);}
  return {top,bottom};
 };
 const auto groupXSpan=[&](const QList<int>& group)->std::pair<int,int>{
  int lo=image.width,hi=0;
  for(const int p:group){lo=std::min(lo,minLeft[p]);hi=std::max(hi,maxRight[p]);}
  return {lo,hi};
 };
 const auto groupYSpan=[&](const QList<int>& group)->std::pair<int,int>{
  int lo=std::numeric_limits<int>::max(),hi=0;
  for(const int p:group){const auto s=ySpan(p);lo=std::min(lo,s.first);hi=std::max(hi,s.second);}
  return {lo,hi};
 };
 // The rows of the panel with fewer that stand beside one of the other's.
 const auto sharedRows=[&](int a,int b){
  const auto& few=rows[rows[a].size()<=rows[b].size()?a:b];const auto& many=rows[rows[a].size()<=rows[b].size()?b:a];
  QList<Row> shared;
  std::copy_if(few.cbegin(),few.cend(),std::back_inserter(shared),[&](const Row& r){return std::any_of(many.cbegin(),many.cend(),[&](const Row& o){
   return 2*std::abs(r.top+r.bottom-o.top-o.bottom)<=std::min(r.bottom-r.top,o.bottom-o.top)+1;});});
  return shared;
 };
 const auto shareRows=[&](int a,int b){
  const auto few=std::min(rows[a].size(),rows[b].size());
  return few>=2&&4*sharedRows(a,b).size()>=3*few;
 };
 // A panel between the two with rows of its own is no column of their table: a list on each side of an article.
 const auto apart=[&](int a,int b){
  const auto& left=panels[panels[a].left()<=panels[b].left()?a:b];const auto& right=panels[panels[a].left()<=panels[b].left()?b:a];
  const int from=std::max(left.top(),right.top()),to=std::min(left.bottom(),right.bottom());
  for(int m=0;m<panels.size();++m){
   // By their middles: a bar across the top of the page can make neighbours overlap by their margins.
   if(panels[m].left()<=left.center().x()||panels[m].right()>=right.center().x()||shareRows(m,a)||shareRows(m,b))continue;
   if(std::count_if(rows[m].cbegin(),rows[m].cend(),[&](const Row& r){return r.top<=to&&r.bottom>=from;})>=2)return true;
  }
  return false;
 };
 // True when another kept-word panel sits horizontally between l and r in their vertical overlap.
 // Pixel-scanning checks run only on direct horizontal neighbours so multi-panel pages stay O(P).
 const auto hasPanelBetween=[&](int l,int r){
  const auto lx=xSpan(l),rx=xSpan(r),ly=ySpan(l),ry=ySpan(r);
  const int lc=(lx.first+lx.second)/2,rc=(rx.first+rx.second)/2;
  const int from=std::max(ly.first,ry.first),to=std::min(ly.second,ry.second);
  if(to<=from||rc<=lc)return false;
  for(int m=0;m<panels.size();++m){
   if(m==l||m==r||rows[m].isEmpty())continue;
   const auto mx=xSpan(m);const int mc=(mx.first+mx.second)/2;
   if(mc<=lc||mc>=rc)continue;
   if(std::count_if(rows[m].cbegin(),rows[m].cend(),[&](const Row& row){return row.top<=to&&row.bottom>=from;})>=2)return true;
  }
  return false;
 };
 // The empty horizontal span [from, to) between words of left panels and right panels overlapping [top, bottom].
 // Falls back to each side's kept-word span (inside any outer table border).
 const auto gapSpanGroups=[&](const QList<int>& ls,const QList<int>& rs,int top,int bottom)->std::pair<int,int>{
  if(!image.valid()||ls.isEmpty()||rs.isEmpty())return {0,0};
  const auto [lMin,lMax]=groupXSpan(ls);const auto [rMin,rMax]=groupXSpan(rs);
  if(lMin>=lMax||rMin>=rMax)return {0,0};
  int from=std::clamp(lMin,0,image.width),to=std::clamp(rMax,0,image.width);
  const auto here=[&](const Word& w){return w.kept&&w.rect.top()<=bottom&&w.rect.bottom()>=top;};
  for(const int l:ls)for(const int w:std::as_const(parts[l]))if(here(job.words[w]))from=std::max(from,job.words[w].rect.right()+1);
  for(const int r:rs)for(const int w:std::as_const(parts[r]))if(here(job.words[w]))to=std::min(to,job.words[w].rect.left());
  return {std::clamp(from,0,image.width),std::clamp(to,0,image.width)};
 };
 // When maxOutliers==0 (which rejects even a 1 px vertical border in the gutter), inset up to 8 px from word edges
 // so PaddleOCR's 2-5 px box jitter stays clear of anti-aliased letters while leaving at least 16 px to check.
 const auto trimInset=[](int from,int to,int maxOutliers)->std::pair<int,int>{
  if(maxOutliers!=0)return {from,to};
  const int inset=std::min(8,std::max(0,(to-from-16)/2));
  return {from+inset,to-inset};
 };
 // The shade of a row of pixels across [from, to), or -1 when it isn't the same all the way.
 const auto rowShade=[&](int from,int to,int y,int maxOutliers)->int{
  if(y<0||y>=image.height||to-from<16)return -1;
  const auto* row=image.row(y);const int first=row[from],middle=row[(from+to)/2],last=row[to-1];
  const int level=std::max(std::min(first,middle),std::min(std::max(first,middle),last));int other=0;
  for(int x=from;x<to;++x)if(std::abs(row[x]-level)>2&&++other>maxOutliers)return -1;
  return level;
 };
 // First y in [top, bottom] where the gap shade steps sharply (>= 5 within 3 rows); -1 when none.
 // When a long cell in [top, bottom] bridges the gap (width < 16), measure each row y between the sides' centres,
 // trimmed only by words overlapping [y-1, y+1], so one long cell never hides a horizontal rule beside it.
 const auto findDividerGroups=[&](const QList<int>& ls,const QList<int>& rs,int top,int bottom,int maxOutliers,int* dividerShade=nullptr)->int{
  top=std::max(0,top);bottom=std::min(bottom,image.height-1);
  if(bottom<=top)return -1;
  auto [rawFrom,rawTo]=gapSpanGroups(ls,rs,top,bottom);
  auto [from,to]=trimInset(rawFrom,rawTo,maxOutliers);
  const bool perRow=to-from<16;
  const auto [lMin,lMax]=groupXSpan(ls);const auto [rMin,rMax]=groupXSpan(rs);
  const int fallbackFrom=std::clamp((lMin+lMax)/2,0,image.width);
  const int fallbackTo=std::clamp((rMin+rMax)/2,0,image.width);
  if(perRow&&fallbackTo-fallbackFrom<16)return -1;
  std::array<int,3> recent{-1,-1,-1};
  for(int y=top;y<=bottom;++y){
   int rowFrom=from,rowTo=to;
   if(perRow){
    rowFrom=fallbackFrom;rowTo=fallbackTo;
    const auto touches=[&](const Word& w){return w.kept&&w.rect.top()<=y+1&&w.rect.bottom()>=y-1;};
    for(const int l:ls)for(const int w:std::as_const(parts[l]))if(touches(job.words[w]))rowFrom=std::max(rowFrom,job.words[w].rect.right()+1);
    for(const int r:rs)for(const int w:std::as_const(parts[r]))if(touches(job.words[w]))rowTo=std::min(rowTo,job.words[w].rect.left());
    std::tie(rowFrom,rowTo)=trimInset(rowFrom,rowTo,maxOutliers);
   }
   const int next=rowShade(rowFrom,rowTo,y,maxOutliers);
   if(next>=0&&std::any_of(recent.cbegin(),recent.cend(),[&](int before){return before>=0&&std::abs(next-before)>=5;})){
    if(dividerShade)*dividerShade=next;
    return y;
   }
   recent[size_t(y%3)]=next;
  }
  return -1;
 };
 const auto findDivider=[&](int l,int r,int top,int bottom,int maxOutliers,int* dividerShade=nullptr)->int{
  return findDividerGroups({l},{r},top,bottom,maxOutliers,dividerShade);
 };
 // Scan horizontal row dividers between two panel groups across their overlapping rows.
 const auto scanGroupDividers=[&](const QList<int>& ls,const QList<int>& rs,int overlapTop,int overlapBottom)->QList<int>{
  struct Span { int top=0,bottom=0; };
  QList<Span> cores;
  const auto addCores=[&](const QList<int>& group){
   for(const int p:group)for(const auto& row:std::as_const(rows[p])){
    const int mid=(row.top+row.bottom)/2;
    if(mid<overlapTop||mid>overlapBottom)continue;
    const int h=std::max(1,row.bottom-row.top+1),pad=h/4;
    cores.append({row.top+pad,std::max(row.top+pad,row.bottom-pad)});
   }
  };
  addCores(ls);addCores(rs);
  if(cores.size()<2)return {};
  std::sort(cores.begin(),cores.end(),[](const Span& a,const Span& b){return a.top<b.top;});
  QList<Span> merged;
  for(const auto& c:std::as_const(cores)){
   if(!merged.isEmpty()&&c.top<=merged.last().bottom)merged.last().bottom=std::max(merged.last().bottom,c.bottom);
   else merged.append(c);
  }
  QList<int> dividers;
  for(qsizetype i=1;i<merged.size();++i){
   const int y=findDividerGroups(ls,rs,merged[i-1].bottom,merged[i].top,4);
   if(y>=0)dividers.append(y);
  }
  return dividers;
 };
 // Horizontal row dividers (lines or sharp shade transitions across the gap) between adjacent panels l and r.
 // Works for both single-line and multi-line cells (including vertically centred cells), while rejecting
 // sparse horizontal rules across two columns of an article (few) and side-by-side windows.
 const auto ruledDividers=[&](int l,int r)->QList<int>{
  if(!image.valid()||rows[l].isEmpty()||rows[r].isEmpty())return {};
  const int overlapTop=std::max(panels[l].top(),panels[r].top()),overlapBottom=std::min(panels[l].bottom(),panels[r].bottom());
  if(overlapBottom<=overlapTop)return {};
  const auto dividers=scanGroupDividers({l},{r},overlapTop,overlapBottom);
  if(dividers.size()<3)return {};
  const int bandCount=int(dividers.size())+1;
  const auto countBands=[&](const QList<Row>& list){
   QList<QList<Row>> grouped(bandCount);
   for(const auto& row:list){
    const int mid=(row.top+row.bottom)/2;
    const int b=int(std::upper_bound(dividers.cbegin(),dividers.cend(),mid)-dividers.cbegin());
    grouped[b].append(row);
   }
   QList<int> counts(bandCount,0);
   for(int b=0;b<bandCount;++b)counts[b]=int(visualRows(grouped[b]).size());
   return counts;
  };
  const auto visL=countBands(rows[l]),visR=countBands(rows[r]);
  int bandsL=0,bandsR=0,bothBands=0,compactBands=0,linesCompactL=0,linesCompactR=0,totalL=0,totalR=0;
  for(int b=0;b<bandCount;++b){
   totalL+=visL[b];totalR+=visR[b];
   if(visL[b]>0)++bandsL;
   if(visR[b]>0)++bandsR;
   if(visL[b]>0&&visR[b]>0){
    ++bothBands;
    if(std::min(visL[b],visR[b])<=5){++compactBands;linesCompactL+=visL[b];linesCompactR+=visR[b];}
   }
  }
  if(bothBands<3||4*bothBands<3*std::min(bandsL,bandsR)||4*compactBands<3*bothBands)return {};
  if(3*linesCompactL<2*totalL||3*linesCompactR<2*totalR)return {};
  return dividers;
 };
 // A booktabs or header-shaded table: aligned single-line rows with no rules inside the body, framed by either
 // a shaded header band on row 0 or top, header and bottom rules across a completely unbroken gap (maxOutliers==0,
 // so even touching tiled windows with a 1 px border between them stay apart) that stops before at least one
 // outer image edge (so borderless edge-to-edge tiled windows with matching tab bars stay apart too).
 const auto headerFramed=[&](int l,int r)->bool{
  if(!image.valid()||image.width<1)return false;
  const auto visL=visualRows(rows[l]),visR=visualRows(rows[r]);
  if(std::min(visL.size(),visR.size())*4<std::max(visL.size(),visR.size())*3)return false;
  const auto beside=visualRows(sharedRows(l,r));
  if(beside.size()<4)return false;
  const int mid0=(beside[0].top+beside[0].bottom)/2,mid1=(beside[1].top+beside[1].bottom)/2;
  int midRuleShade=-1;
  const int midRuleY=findDivider(l,r,mid0,mid1,0,&midRuleShade);
  if(midRuleY<0)return false;
  for(qsizetype i=2;i<beside.size();++i){
   const int a=(beside[i-1].top+beside[i-1].bottom)/2,b=(beside[i].top+beside[i].bottom)/2;
   if(findDivider(l,r,a,b,4)>=0)return false;
  }
  const auto unbrokenShade=[&](const Row& row)->int{
   auto [rawFrom,rawTo]=gapSpanGroups({l},{r},row.top,row.bottom);
   auto [from,to]=trimInset(rawFrom,rawTo,0);
   return rowShade(from,to,(row.top+row.bottom)/2,0);
  };
  const auto stopsBeforeEdge=[&](int y,int shade){
   if(y<0||y>=image.height||shade<0)return false;
   const auto* row=image.row(y);
   return std::abs(int(row[0])-shade)>=5||std::abs(int(row[image.width-1])-shade)>=5;
  };
  const int body1=unbrokenShade(beside[1]),bodyMid=unbrokenShade(beside[beside.size()/2]),bodyLast=unbrokenShade(beside.last());
  if(body1<0||bodyMid<0||bodyLast<0||std::abs(body1-bodyMid)>2||std::abs(body1-bodyLast)>2)return false;
  const int h0=std::max(8,beside[0].bottom-beside[0].top+1);
  const int topSpan=std::max(24,h0*3/2);
  const bool topStep=findDivider(l,r,std::max(0,beside[0].top-topSpan),mid0,0)>=0;
  const int hdrShade=unbrokenShade(beside[0]);
  if(hdrShade>=0&&std::abs(hdrShade-body1)>=5&&(topStep||beside[0].top<h0)&&stopsBeforeEdge(mid0,hdrShade))return true;
  const int hLast=std::max(8,beside.last().bottom-beside.last().top+1);
  const int bottomSpan=std::max(24,hLast*3/2);
  const int midLast=(beside.last().top+beside.last().bottom)/2;
  return topStep&&stopsBeforeEdge(midRuleY,midRuleShade)&&findDivider(l,r,midLast,std::min(image.height-1,beside.last().bottom+bottomSpan),0)>=0;
 };
 struct Pair { int l=0,r=0,dx=0; };
 QList<Pair> pairs;
 for(int a=0;a<panels.size();++a)for(int b=a+1;b<panels.size();++b){
  const int l=panels[a].center().x()<=panels[b].center().x()?a:b,r=l==a?b:a;
  pairs.append({l,r,panels[r].center().x()-panels[l].center().x()});
 }
 std::stable_sort(pairs.begin(),pairs.end(),[](const Pair& x,const Pair& y){return x.dx<y.dx;});
 struct PairDividers { int l=0,r=0;QList<int> ys; };
 QList<PairDividers> allDividers;
 const auto unite=[&](int a,int b){
  if(whole[a]==whole[b])return;
  const int from=std::max(whole[a],whole[b]),to=std::min(whole[a],whole[b]);
  for(auto& w:whole)if(w==from)w=to;
 };
 for(const auto& pair:std::as_const(pairs)){
  const int a=pair.l,b=pair.r;
  if(whole[a]==whole[b]||apart(a,b))continue;
  const bool neighbour=!hasPanelBetween(a,b);
  if(neighbour){
   if(const auto divs=ruledDividers(a,b);!divs.isEmpty()){
    allDividers.append({a,b,divs});
    unite(a,b);
    continue;
   }
  }
  if(!shareRows(a,b))continue;
  if(std::min(typical[a],typical[b])<=2||(neighbour&&headerFramed(a,b)))unite(a,b);
 }
 const auto sameColumn=[](std::pair<int,int> a,std::pair<int,int> b){
  const int ov=std::min(a.second,b.second)-std::max(a.first,b.first);
  const int narrow=std::min(a.second-a.first,b.second-b.first);
  return ov>0&&narrow>0&&2*ov>=narrow;
 };
 struct Column { int left=0,right=0;QList<int> memberPanels; };
 const auto groupColumns=[&](const QList<int>& comp){
  QList<int> byX=comp;
  std::sort(byX.begin(),byX.end(),[&](int a,int b){return xSpan(a).first<xSpan(b).first;});
  QList<Column> cols;
  for(const int p:std::as_const(byX)){
   const auto xs=xSpan(p);
   int match=-1;
   for(int c=0;c<cols.size();++c)if(sameColumn({cols[c].left,cols[c].right},xs)){match=c;break;}
   if(match>=0){cols[match].left=std::min(cols[match].left,xs.first);cols[match].right=std::max(cols[match].right,xs.second);cols[match].memberPanels.append(p);}
   else cols.append({xs.first,xs.second,{p}});
  }
  return cols;
 };
 const auto isRuledRoot=[&](int root){
  return std::any_of(allDividers.cbegin(),allDividers.cend(),[&](const PairDividers& pd){return whole[pd.l]==root&&whole[pd.r]==root;});
 };
 // On a 3+ column grid table, a short header's vertical gridline can cause panels() to split one column
 // horizontally into stacked sub-panels (e.g. header, top rows, bottom rows) while another column stays whole.
 // Absorb any standalone sub-panel that lies horizontally inside one column of an already-ruled table, sits
 // vertically beside that table's rows, and is separated from its column mate by a horizontal divider across
 // the table gap.
 if(!allDividers.isEmpty()){
  for(bool changed=true;changed;){
   changed=false;
   QList<QList<int>> comps(panels.size());
   for(int p=0;p<panels.size();++p)comps[whole[p]].append(p);
   for(int root=0;root<panels.size();++root){
    const auto& comp=comps[root];
    if(comp.size()<2||!isRuledRoot(root))continue;
    const auto [compTop,compBottom]=groupYSpan(comp);
    const auto cols=groupColumns(comp);
    if(cols.size()<2)continue;
    for(int q=0;q<panels.size();++q){
     if(whole[q]==root||comps[whole[q]].size()!=1||rows[q].isEmpty())continue;
     const auto qy=ySpan(q);
     if(qy.second<compTop||qy.first>compBottom)continue;
     const auto qx=xSpan(q);
     int colIdx=-1,matches=0;
     for(int c=0;c<cols.size();++c)if(sameColumn({cols[c].left,cols[c].right},qx)){colIdx=c;++matches;}
     if(matches!=1)continue;
     // Nearest column mate vertically above or below q.
     int mate=-1,bestGap=std::numeric_limits<int>::max();
     for(const int p:cols[colIdx].memberPanels){
      const auto py=ySpan(p);
      const int gap=std::max(qy.first-py.second,py.first-qy.second);
      if(gap<bestGap){bestGap=gap;mate=p;}
     }
     if(mate<0)continue;
     const auto my=ySpan(mate);
     const int bandTop=qy.second<my.first?qy.second:my.second;
     const int bandBot=qy.second<my.first?my.first:qy.first;
     if(bandBot<=bandTop)continue;
     // Verify a horizontal divider between q and mate across the gap to an adjacent column in this table.
     bool dividerFound=false;
     for(const int nc:{colIdx-1,colIdx+1}){
      if(nc<0||nc>=cols.size())continue;
      const QList<int> sideQ{q,mate};
      const auto& sideN=cols[nc].memberPanels;
      const auto& leftSide=nc<colIdx?sideN:sideQ;
      const auto& rightSide=nc<colIdx?sideQ:sideN;
      if(findDividerGroups(leftSide,rightSide,bandTop-6,bandBot+6,4)>=0){dividerFound=true;break;}
     }
     if(dividerFound){unite(root,q);changed=true;break;}
    }
    if(changed)break;
   }
  }
 }
 // Group panels by connected component (ordered by each component's earliest panel index).
 QList<QList<int>> components(panels.size());
 for(int p=0;p<panels.size();++p)components[whole[p]].append(p);
 struct OrderedEntry { int index=0,band=-1,col=-1,bandTop=0,bandBottom=0,bandMaxH=0;bool rowOrder=false; };
 QList<QList<OrderedEntry>> orderedParts(panels.size());
 bool anyRowBanded=false;
 for(int root=0;root<panels.size();++root){
  auto& comp=components[root];
  if(comp.isEmpty())continue;
  const bool hasRuled=comp.size()>=2&&isRuledRoot(root);
  QList<int> ys;
  QList<Column> cols;
  QList<QList<int>> gapDivs;
  if(hasRuled){
   cols=groupColumns(comp);
   gapDivs.resize(std::max<qsizetype>(0,cols.size()-1));
   for(int c=0;c+1<cols.size();++c){
    const auto [lTop,lBot]=groupYSpan(cols[c].memberPanels);
    const auto [rTop,rBot]=groupYSpan(cols[c+1].memberPanels);
    const int oTop=std::max(lTop,rTop),oBot=std::min(lBot,rBot);
    if(oBot>oTop){
     gapDivs[c]=scanGroupDividers(cols[c].memberPanels,cols[c+1].memberPanels,oTop,oBot);
     ys+=gapDivs[c];
    }
   }
   if(ys.isEmpty()){
    for(const auto& pd:std::as_const(allDividers))if(whole[pd.l]==root&&whole[pd.r]==root)ys+=pd.ys;
   }
  }
  if(!ys.isEmpty()){
   // Cluster divider y coordinates from adjacent column gaps into one shared row grid.
   std::sort(ys.begin(),ys.end());
   QList<int> grid;
   for(qsizetype i=0;i<ys.size();){
    qsizetype j=i+1;while(j<ys.size()&&ys[j]-ys[i]<=6)++j;
    grid.append(ys[(i+j)/2]);i=j;
   }
   // Map each column to the grid dividers found on its adjacent gap(s) so a row-spanning merged cell whose
   // adjacent gap has no rule across its middle stays whole in the band where it begins.
   QList<QList<int>> colGrid(cols.size());
   const auto addGapToCol=[&](int col,const QList<int>& divs){
    for(const int y:divs){
     int best=-1,bestDist=7;
     for(int g=0;g<grid.size();++g){const int d=std::abs(grid[g]-y);if(d<bestDist){bestDist=d;best=g;}}
     if(best>=0)colGrid[col].append(best);
    }
   };
   for(int c=0;c<cols.size();++c){
    if(c>0&&c-1<gapDivs.size())addGapToCol(c,gapDivs[c-1]);
    if(c<gapDivs.size())addGapToCol(c,gapDivs[c]);
    std::sort(colGrid[c].begin(),colGrid[c].end());
    colGrid[c].erase(std::unique(colGrid[c].begin(),colGrid[c].end()),colGrid[c].end());
    if(colGrid[c].isEmpty()){for(int g=0;g<grid.size();++g)colGrid[c].append(g);}
   }
   // Keep every word of a single engine line together in one (band, col) so a long cell reaching across a
   // panel boundary stays whole. Measure each line's vertical span from its kept words (falling back to all
   // words only when none are kept) so a large dropped box cannot shift a line into another band.
   struct LineSlot { int top=0,bottom=0,allTop=0,allBottom=0,col=0,firstIndex=0,keptWords=0; };
   QHash<int,LineSlot> lineSlots;
   QList<int> compWords;
   for(int col=0;col<cols.size();++col){
    for(const int p:cols[col].memberPanels)for(const int i:std::as_const(parts[p])){
     compWords.append(i);
     const auto& w=job.words[i];
     auto it=lineSlots.find(w.line);
     if(it==lineSlots.end()){
      LineSlot s;s.allTop=w.rect.top();s.allBottom=w.rect.bottom();s.col=col;s.firstIndex=i;
      if(w.kept){s.top=w.rect.top();s.bottom=w.rect.bottom();s.keptWords=1;}
      lineSlots.insert(w.line,s);
     }else{
      it->allTop=std::min(it->allTop,w.rect.top());it->allBottom=std::max(it->allBottom,w.rect.bottom());
      if(w.kept){
       if(it->keptWords==0){it->top=w.rect.top();it->bottom=w.rect.bottom();}
       else{it->top=std::min(it->top,w.rect.top());it->bottom=std::max(it->bottom,w.rect.bottom());}
       ++it->keptWords;
      }
      if(i<it->firstIndex){it->firstIndex=i;it->col=col;}
     }
    }
   }
   const qsizetype bandCount=grid.size()+1;
   QHash<int,int> lineBand;
   QList<QList<QList<Row>>> bandColRows(bandCount,QList<QList<Row>>(cols.size()));
   QList<int> bandTop(bandCount,std::numeric_limits<int>::max()),bandBottom(bandCount,0),bandMaxH(bandCount,0);
   QList<bool> bandHasKept(bandCount,false);
   for(auto it=lineSlots.cbegin();it!=lineSlots.cend();++it){
    const auto& s=it.value();
    const int top=s.keptWords>0?s.top:s.allTop,bot=s.keptWords>0?s.bottom:s.allBottom;
    const int mid=(top+bot)/2;
    int band=0;
    for(const int gIdx:std::as_const(colGrid[s.col])){if(grid[gIdx]<=mid)band=gIdx+1;else break;}
    lineBand.insert(it.key(),band);
    if(s.keptWords>0){
     bandColRows[band][s.col].append({top,bot,s.keptWords});
     if(!bandHasKept[band]){bandTop[band]=top;bandBottom[band]=bot;bandMaxH[band]=bot-top+1;bandHasKept[band]=true;}
     else{bandTop[band]=std::min(bandTop[band],top);bandBottom[band]=std::max(bandBottom[band],bot);bandMaxH[band]=std::max(bandMaxH[band],bot-top+1);}
    }else if(!bandHasKept[band]){
     bandTop[band]=std::min(bandTop[band],top);bandBottom[band]=std::max(bandBottom[band],bot);bandMaxH[band]=std::max(bandMaxH[band],bot-top+1);
    }
   }
   // Inside a band separated by section headers or midrules, several separate 1-line rows have 1-to-1 aligned
   // visual rows across active columns with either inner row gaps comparable to the table's own cross-divider
   // gaps (at least 0.6 of the median gap between consecutive bands and at least a third of line height, so airy
   // wrapped cells whose inner gap is smaller than the padded cross-divider gap stay cell by cell) or narrow
   // (<= 2 word) entries on every line of a column. Keep engine row order in such bands; copy cell by cell otherwise.
   QList<int> dividerGaps;
   int prevBandBot=-1;
   for(qsizetype b=0;b<bandCount;++b){
    if(!bandHasKept[b]){prevBandBot=-1;continue;}
    if(prevBandBot>=0&&bandTop[b]>prevBandBot)dividerGaps.append(bandTop[b]-prevBandBot-1);
    prevBandBot=bandBottom[b];
   }
   int refGap=-1;
   if(!dividerGaps.isEmpty()){
    std::nth_element(dividerGaps.begin(),dividerGaps.begin()+dividerGaps.size()/2,dividerGaps.end());
    refGap=dividerGaps[dividerGaps.size()/2];
   }
   QList<bool> bandRowOrder(bandCount,false);
   for(qsizetype b=0;b<bandCount;++b){
    QList<QList<Row>> active;
    for(int c=0;c<cols.size();++c)if(!bandColRows[b][c].isEmpty())active.append(visualRows(bandColRows[b][c]));
    if(active.size()<2)continue;
    const qsizetype k=active.first().size();
    if(k<2)continue;
    bool paired=true;
    for(qsizetype c=1;c<active.size()&&paired;++c){
     if(active[c].size()!=k){paired=false;break;}
     for(qsizetype r=0;r<k;++r){
      const auto& a=active[0][r];const auto& d=active[c][r];
      if(2*std::abs(a.top+a.bottom-d.top-d.bottom)>std::min(a.bottom-a.top,d.bottom-d.top)+1){paired=false;break;}
     }
    }
    if(!paired)continue;
    bool narrowCol=false;
    QList<int> innerGaps,pitches,heights;
    for(const auto& colRows:std::as_const(active)){
     if(std::all_of(colRows.cbegin(),colRows.cend(),[](const Row& r){return r.words<=2;}))narrowCol=true;
     for(qsizetype r=0;r<colRows.size();++r){
      heights.append(std::max(1,colRows[r].bottom-colRows[r].top+1));
      if(r>0){
       innerGaps.append(std::max(0,colRows[r].top-colRows[r-1].bottom-1));
       pitches.append((colRows[r].top+colRows[r].bottom-colRows[r-1].top-colRows[r-1].bottom)/2);
      }
     }
    }
    bool separateRows=false;
    if(!innerGaps.isEmpty()&&!heights.isEmpty()){
     std::nth_element(innerGaps.begin(),innerGaps.begin()+innerGaps.size()/2,innerGaps.end());
     std::nth_element(pitches.begin(),pitches.begin()+pitches.size()/2,pitches.end());
     std::nth_element(heights.begin(),heights.begin()+heights.size()/2,heights.end());
     const int medGap=innerGaps[innerGaps.size()/2],medPitch=pitches[pitches.size()/2],medH=heights[heights.size()/2];
     if(refGap>0)separateRows=5*medGap>=3*refGap&&3*medGap>=medH;
     else separateRows=k>=3&&2*medPitch>3*medH;
    }
    if(narrowCol||separateRows)bandRowOrder[b]=true;
   }
   struct Item { int band=0,col=0,index=0; };
   QList<Item> items;items.reserve(compWords.size());
   for(const int i:std::as_const(compWords)){
    const int lineId=job.words[i].line;
    items.append({lineBand.value(lineId),lineSlots.value(lineId).col,i});
   }
   std::sort(items.begin(),items.end(),[&](const Item& a,const Item& b){
    if(a.band!=b.band)return a.band<b.band;
    if(!bandRowOrder[a.band]&&a.col!=b.col)return a.col<b.col;
    return a.index<b.index;
   });
   for(const auto& item:std::as_const(items)){
    orderedParts[root].append({item.index,item.band,item.col,bandTop[item.band],bandBottom[item.band],bandMaxH[item.band],bandRowOrder[item.band]});
   }
   anyRowBanded=true;
  }else{
   QList<int> merged;
   for(const int p:std::as_const(comp))merged+=parts[p];
   std::sort(merged.begin(),merged.end());
   for(const int i:std::as_const(merged))orderedParts[root].append(OrderedEntry{i});
  }
 }
 if(!anyRowBanded&&std::count_if(orderedParts.cbegin(),orderedParts.cend(),[](const QList<OrderedEntry>& part){return !part.isEmpty();})<2)return job;
 Recognition out;int block=-1;
 for(const auto& part:std::as_const(orderedParts)){
  int before=-1,beforeBand=-1,beforeCol=-1,beforeBandBottom=0,beforeBandMaxH=0;
  for(const auto& entry:part){
   const int i=entry.index;Word word=job.words[i];
   if(before<0||job.words[before].line!=word.line){
    Line line=job.lines.value(word.line);
    // The engine's own rule for a paragraph gap, whose blocks counted the other columns' lines too.
    // In a row-banded table, measure gaps between rows from the bottom of the whole previous band to the top
    // of the next band so blank lines never depend on whether the last cell of a row was shorter.
    if(before<0)++block;
    else if(entry.band>=0){
     if(entry.band!=beforeBand){
      if(5*(entry.bandTop-beforeBandBottom-1)>6*std::max(entry.bandMaxH,beforeBandMaxH))++block;
     }else if(entry.rowOrder||entry.col==beforeCol){
      if(5*(line.rect.top()-out.lines.last().rect.bottom()-1)>6*std::max(line.rect.height(),out.lines.last().rect.height()))++block;
     }
    }else if(5*(line.rect.top()-out.lines.last().rect.bottom()-1)>6*std::max(line.rect.height(),out.lines.last().rect.height()))++block;
    line.block=block;out.lines.append(line);
   }else if(before!=i-1)word.attach=false;  // the word it joined went to another panel
   word.line=int(out.lines.size())-1;out.words.append(std::move(word));
   before=i;beforeBand=entry.band;beforeCol=entry.col;beforeBandBottom=entry.bandBottom;beforeBandMaxH=entry.bandMaxH;
  }
 }
 return out;
}
QString copiedText(const Recognition& job,QList<int>* lineTops,QList<TextResult::Sides>* lineSides){
 QString text;int line=-1,block=-1;
 for(qsizetype i=0;i<job.words.size();++i){
  const auto& word=job.words[i];
  if(!word.kept)continue;
  if(word.line!=line){
   const int wordBlock=job.lines.value(word.line).block,top=job.lines.value(word.line).rect.top();
   if(line>=0){text+=wordBlock!=block?QStringLiteral("\n\n"):QStringLiteral("\n");if(wordBlock!=block&&lineTops)lineTops->append(top);if(wordBlock!=block&&lineSides)lineSides->append({-1,-1});}
   if(lineTops)lineTops->append(top);
   if(lineSides)lineSides->append({word.rect.left(),word.rect.right()});
   line=word.line;block=wordBlock;
  }else if(!(word.attach&&i>0&&job.words[i-1].kept&&job.words[i-1].line==word.line))text+=QLatin1Char(' ');
  // A join counts only with the word it was made with: when that one was
  // dropped, the space stays.
  text+=word.text;
  if(lineSides){auto& sides=lineSides->last();sides.left=std::min(sides.left,word.rect.left());sides.right=std::max(sides.right,word.rect.right());}
 }
 if(lineSides)for(qsizetype i=lineSides->size()-2;i>=0;--i)if(lineSides->at(i).left<0)(*lineSides)[i]=lineSides->at(i+1);
 return text;
}
}
