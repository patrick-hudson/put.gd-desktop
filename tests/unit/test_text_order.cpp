// #2852: PaddleOCR reads a page in rows across its columns. The copied text of a tall page has to give one column
// after the other, while everything Quick redact and the check before uploading work with stays as the engine gave it.
#include "core/QrImage.h"
#include "core/TextJobProtocol.h"
#include "editor/QuickRedact.h"
#include "editor/TextLayer.h"
#include "ocr/CodeReader.h"
#include "ocr/OrtLoader.h"
#include "ocr/PaddleEngine.h"
#include "ocr/RecognitionBackend.h"
#include "ocr/Words.h"
#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QScopeGuard>
#include <QTest>
#include <cmath>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
using namespace putgd;
using namespace putgd::ocr;
namespace {
struct Cell { int x=0,y=0;QString text; };
// Stands in for PaddleOCR: the words of a painted page row by row, each cell a line of its own, as the engine makes
// them when a gap is wide. Its time can run out after some rows.
class RowEngine final:public RecognitionBackend {
public:
 RowEngine(const QList<Cell>& cells,const QFontMetrics& metrics,int rows=-1,const QString& name=QStringLiteral("paddle")):name_(name) {
  out_.truncated=rows>=0;int previous=-1,block=0,row=-1;
  for(const auto& cell:cells){
   if(cell.y!=previous)++row;
   if(rows>=0&&row>=rows)break;
   if(previous>=0&&cell.y-previous-metrics.height()>metrics.height()*6/5)++block;
   previous=cell.y;
   const int line=int(out_.recognition.lines.size());int x=cell.x;
   out_.recognition.lines.append({QRect(cell.x,cell.y,metrics.horizontalAdvance(cell.text),metrics.height()),block});
   for(const auto& text:cell.text.split(' ')){
    Word word;word.text=text;word.rect=QRect(x,cell.y,metrics.horizontalAdvance(text),metrics.height());word.confidence=95;word.line=line;word.lineHeight=metrics.height();
    out_.recognition.words.append(word);x+=metrics.horizontalAdvance(text+' ');
   }
  }
 }
 QString name() const override {return name_;}
 bool needsProfile() const override {return false;}
 BackendOutput recognize(const BackendInput&) override {return out_;}
private:
 QString name_;BackendOutput out_;
};
QFont font() {QFont f(QStringLiteral("DejaVu Sans"));f.setPixelSize(20);return f;}
struct Read { TextResult result;QStringList marks; };
Read read(const QSize& size,const QList<Cell>& cells,bool panels,int rows=-1,const QString& engine=QStringLiteral("paddle"),const QImage& paper={}) {
 const QFontMetrics metrics(font());QImage page(size,QImage::Format_Grayscale8);page.fill(255);if(!paper.isNull())page=paper;
 {QPainter painter(&page);painter.setFont(font());for(const auto& cell:cells)painter.drawText(cell.x,cell.y+metrics.ascent(),cell.text);}
 RowEngine backend(cells,metrics,rows,engine);
 JobOptions options;options.words=options.candidates=true;options.panels=panels;
 Read out;out.result=toTextResult(recognizeImage({page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},options,&backend),options);
 // As the editor hands the candidates to Quick redact, which the check before uploading runs too.
 QList<editor::RecognizedWord> found;for(const auto& word:out.result.candidates)found.append({word.text,word.rect,word.confidence,0,word.second});
 QList<editor::RecognizedCode> codes;editor::TextLayer::exclude(found,codes,{});
 for(const auto& match:editor::quickRedact::find(found,{"email","phone","ip","card","key"})){QStringList words;for(const int w:match.words)words.append(found[w].text);out.marks.append(match.category+": "+words.join(' '));}
 return out;
}
// Two columns of 45 lines. The left one has a paragraph gap where the right one goes on.
constexpr int gapRow=12;
QString leftLine(int i) {return i==20?QStringLiteral("write to jane.doe@example.com about it"):QStringLiteral("the left column has its line %1 here").arg(i);}
QString rightLine(int i) {return i==30?QStringLiteral("call 555-010-0199 before the meeting"):QStringLiteral("and on the right this is line %1").arg(i);}
int top(int i) {return 20+i*43;}
QList<Cell> columns() {
 QList<Cell> cells;
 for(int i=0;i<45;++i){if(i!=gapRow)cells.append({60,top(i),leftLine(i)});cells.append({1060,top(i),rightLine(i)});}
 return cells;
}
QList<std::tuple<QString,QRect,int,bool>> plain(const QList<TextWord>& words) {QList<std::tuple<QString,QRect,int,bool>> out;for(const auto& w:words)out.append({w.text,w.rect,w.confidence,w.second});return out;}
}
class TextOrder final:public QObject {
 Q_OBJECT
private slots:
 void columnsAreCopiedOneAfterTheOther_data() {
  QTest::addColumn<int>("rows");
  QTest::newRow("whole page")<<45;
  QTest::newRow("time ran out")<<35;
 }
 void columnsAreCopiedOneAfterTheOther() {
  QFETCH(int,rows);
  const auto now=read({2000,2000},columns(),true,rows),before=read({2000,2000},columns(),false,rows);
  // A blank line takes the top of the line after it.
  QStringList lines;QList<int> tops;
  for(int i=0;i<rows;++i){if(i==gapRow){lines.append(QString());tops.append(top(i+1));}else{lines.append(leftLine(i));tops.append(top(i));}}
  lines.append(QString());tops.append(top(0));
  for(int i=0;i<rows;++i){lines.append(rightLine(i));tops.append(top(i));}
  QCOMPARE(now.result.text,lines.join('\n'));
  QCOMPARE(now.result.lineTops,tops);
  // Nothing else moves.
  QVERIFY(before.result.text.startsWith(leftLine(0)+'\n'+rightLine(0)+'\n'+leftLine(1)+'\n'));
  // The editor's words follow the copied text, so selecting and Copy all text there go down one column at a time.
  QStringList words;for(const auto& word:std::as_const(now.result.words))words.append(word.text);
  QCOMPARE(words.join(' '),now.result.text.simplified());
  auto was=plain(before.result.words),is=plain(now.result.words);QVERIFY(was!=is);
  const auto byPlace=[](const auto& a,const auto& b){return std::pair(std::get<1>(a).top(),std::get<1>(a).left())<std::pair(std::get<1>(b).top(),std::get<1>(b).left());};
  std::sort(was.begin(),was.end(),byPlace);std::sort(is.begin(),is.end(),byPlace);QCOMPARE(is,was);
  QCOMPARE(plain(now.result.candidates),plain(before.result.candidates));
  QCOMPARE(now.marks,before.marks);
  QCOMPARE(now.marks,(QStringList{"email: jane.doe@example.com","phone: 555-010-0199"}));
  QCOMPARE(now.result.truncated,before.result.truncated);
 }
 // A documentation page: the lists on both sides have the same rows, the article between them has its own.
 void listsBesideAnArticleStayApart() {
  QList<Cell> cells;QStringList left,middle,right;
  for(int i=0;i<30;++i){
   left.append(QStringLiteral("Chapter %1").arg(i));right.append(QStringLiteral("Section %1").arg(i));
   cells.append({60,20+i*60,left.last()});cells.append({1700,20+i*60,right.last()});
  }
  for(int i=0;i<40;++i){middle.append(QStringLiteral("the article between the two lists has its own line %1").arg(i));cells.append({600,35+i*43,middle.last()});}
  std::stable_sort(cells.begin(),cells.end(),[](const Cell& a,const Cell& b){return a.y<b.y;});
  auto lines=read({2000,2000},cells,true).result.text.split('\n');lines.removeAll(QString());
  QCOMPARE(lines,left+middle+right);
  // The same when a bar across the top makes the panels overlap by their margins.
  RowEngine backend(cells,QFontMetrics(font()));
  lines=copiedText(inPanelOrder(backend.recognize({}).recognition,{QRect(40,0,360,1850),QRect(390,0,1290,1850),QRect(1670,0,300,1850)},{})).split('\n');lines.removeAll(QString());
  QCOMPARE(lines,left+middle+right);
 }
 void otherPagesAreCopiedAsBefore_data() {
  QTest::addColumn<QSize>("size");QTest::addColumn<QList<Cell>>("cells");QTest::addColumn<QString>("engine");
  const auto two=columns();
  QTest::newRow("just under four megapixels")<<QSize(1999,2000)<<two<<"paddle";
  QTest::newRow("an engine that makes its own panels")<<QSize(2000,2000)<<two<<"tesseract";
  QList<Cell> one,table;
  for(int i=0;i<45;++i){
   one.append({60,20+i*43,QStringLiteral("one column of text that goes on over most of the page, this is its line %1 and it is as long as the others").arg(i)});
   table.append({60,20+i*43,QStringLiteral("report-%1.pdf").arg(i)});
   table.append({900,20+i*43,QStringLiteral("%1 KB").arg(100+i)});table.append({1500,20+i*43,QStringLiteral("Dec %1").arg(1+i%30)});
  }
  QTest::newRow("one column")<<QSize(2000,2000)<<one<<"paddle";
  QTest::newRow("a table with wide gaps")<<QSize(2000,2000)<<table<<"paddle";
  // Only the first column is narrow, and the one in the middle has more lines than the others.
  QList<Cell> wrapped;
  for(int i=0;i<44;++i){
   if(i%2==0)wrapped.append({60,20+i*43,QStringLiteral("report-%1.pdf").arg(i)});
   wrapped.append({600,20+i*43,QStringLiteral("what is in the file %1").arg(i)});
   if(i%2==0)wrapped.append({1400,20+i*43,QStringLiteral("the people who wrote it %1").arg(i)});
  }
  QTest::newRow("a table with wrapped cells")<<QSize(2000,2000)<<wrapped<<"paddle";
 }
 void otherPagesAreCopiedAsBefore() {
  QFETCH(QSize,size);QFETCH(QList<Cell>,cells);QFETCH(QString,engine);
  const auto now=read(size,cells,true,-1,engine),before=read(size,cells,false,-1,engine);
  QCOMPARE(now.result.text,before.result.text);QCOMPARE(now.result.lineTops,before.result.lineTops);
  QCOMPARE(plain(now.result.words),plain(before.result.words));QCOMPARE(plain(now.result.candidates),plain(before.result.candidates));
 }
 // #2940: PaddleOCR's box around a line has a margin, so letters 3 px high arrive in a box of 11 px. The letters decide.
 void aLineTooSmallToReadIsNotCopied_data() {
  QTest::addColumn<QString>("text");QTest::addColumn<int>("ink");QTest::addColumn<bool>("copied");
  QTest::newRow("3 px letters")<<"Tmmut2"<<3<<false;
  QTest::newRow("3 px letters, read as one")<<"m"<<3<<false;
  QTest::newRow("5 px letters")<<"sea"<<5<<true;
  QTest::newRow("a Chinese character of one stroke")<<QString(QChar(0x4e00))<<2<<true;
  QTest::newRow("Japanese letters of flat strokes")<<QStringLiteral("ここ")<<2<<true;
  QTest::newRow("a symbol of code")<<"=="<<4<<true;
 }
 void aLineTooSmallToReadIsNotCopied() {
  QFETCH(QString,text);QFETCH(int,ink);QFETCH(bool,copied);
  QImage page(200,60,QImage::Format_Grayscale8);page.fill(255);
  const auto bar=[&](const QRect& r){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=0;};
  // The word below reaches into the last row of the small line's box.
  for(int x=20;x<60;x+=6)bar({x,24,3,ink});
  bar({20,30,40,14});
  Recognition job;job.lines={{QRect(16,20,48,11)},{QRect(16,30,48,16)}};
  for(int i=0;i<2;++i){Word word;word.text=i==0?text:QStringLiteral("TIMBER");word.rect=job.lines[i].rect;word.confidence=90;word.line=i;word.lineHeight=word.rect.height();job.words.append(word);}
  applyCopyFilter(job,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},{});
  QCOMPARE(copiedText(job),copied?text+"\nTIMBER":QStringLiteral("TIMBER"));
 }
 // #2940: a tight box around such letters holds more of their grey edges than background, which made its margin look like ink.
 void aTightBoxAroundTinyLettersIsNotCopied() {
  QImage page(200,60,QImage::Format_Grayscale8);page.fill(255);
  for(int y=21;y<24;++y)for(int x=20;x<44;++x)page.scanLine(y)[x]=x%3?187:100;
  Recognition job;job.lines={{QRect(20,20,24,5)}};
  Word word;word.text=QStringLiteral("PILNTTs");word.rect=job.lines[0].rect;word.confidence=90;word.lineHeight=5;job.words={word};
  applyCopyFilter(job,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},{});
  QCOMPARE(copiedText(job),QString());
 }
 // #3026: a code in one of two columns is copied beside the lines around it, in the column it stands in.
 void aCodeStaysInItsColumn_data() {
  QTest::addColumn<QRect>("code");QTest::addColumn<QString>("before");
  QTest::newRow("right column")<<QRect(1100,1000,120,120)<<rightLine(25);
  QTest::newRow("left column")<<QRect(100,1000,120,120)<<leftLine(25);
  QTest::newRow("under the right column")<<QRect(1100,1960,30,30)<<QString();
  QTest::newRow("under the left column")<<QRect(100,1960,30,30)<<rightLine(0);
 }
 void aCodeStaysInItsColumn() {
  QFETCH(QRect,code);QFETCH(QString,before);
  auto result=read({2000,2000},columns(),true).result;QVERIFY(result.lineSides.isEmpty());
  // The sides go to the parent only with a code to place; here they come from the words.
  int word=0;for(const auto& line:result.text.split('\n')){
   if(line.isEmpty()){result.lineSides.append(TextResult::Sides{});continue;}
   const int last=word+int(line.count(' '));result.lineSides.append({result.words[word].rect.left(),result.words[last].rect.right()});word=last+1;
  }
  for(qsizetype i=result.lineSides.size()-2;i>=0;--i)if(result.lineSides[i]==TextResult::Sides{})result.lineSides[i]=result.lineSides[i+1];
  TextCode qr;qr.format="QRCode";qr.text="https://example.com/menu";qr.length=qr.text.size();qr.quad={code.topLeft(),code.topRight(),code.bottomRight(),code.bottomLeft()};result.codes={qr};
  textjob::Options options;options.words=true;options.languages={"eng"};TextResult decoded;
  QVERIFY(textjob::decodeResult(textjob::encodeResult(result,options),{2000,2000,2000,6000},options,decoded));QCOMPARE(decoded.lineSides,result.lineSides);
  auto lines=textjob::copyText(decoded).split('\n');lines.removeAll(QString());
  const auto at=lines.indexOf(qr.text);QVERIFY(at>0);QCOMPARE(lines.value(at+1),before);
  // In a text read across the page it goes where it always went: by its height alone.
  auto across=read({2000,2000},columns(),false).result;across.codes={qr};auto plain=across;
  across.lineSides=QList<TextResult::Sides>(across.lineTops.size(),{0,10});QCOMPARE(textjob::copyText(across),textjob::copyText(plain));
 }
 // Few lines, a code far taller than they stand apart, and rows whose cells don't start at quite the same height.
 void aCodeAmongFewLines() {
  const auto copied=[](const QString& text,const QList<int>& tops,const QList<TextResult::Sides>& sides,const QRect& at){
   TextResult result;result.text=text;result.lineTops=tops;result.lineSides=sides;
   TextCode qr;qr.format="QRCode";qr.text="code";qr.length=4;qr.quad={at.topLeft(),at.topRight(),at.bottomRight(),at.bottomLeft()};result.codes={qr};return textjob::copyText(result);
  };
  const TextResult::Sides left{10,90},right{200,290};
  // Above the first line of the right column, after the space that parts the columns.
  QCOMPARE(copied("a\nb\nc\n\nd\ne",{300,330,360,330,330,360},{left,left,left,right,right,right},{200,20,300,300}),QString("a\nb\nc\n\ncode\nd\ne"));
  QCOMPARE(copied("a\nb\nc\nd",{100,92,130,122},{left,right,left,right},{200,100,20,20}),QString("a\nb\ncode\nc\nd"));
  // Between two paragraphs of the right column, the first of which ends with a short line; and under the left column,
  // which ends with one, with a line across the foot of the page.
  const TextResult::Sides end{200,220},wide{10,290};
  QCOMPARE(copied("a\nb\n\nc\nd\n\ne",{100,130,100,100,130,300,300},{left,left,right,right,end,wide,wide},{240,160,40,40}),QString("a\nb\n\nc\nd\n\ncode\ne"));
  QCOMPARE(copied("a\nb\n\nc\nd\n\ne",{100,130,100,100,130,300,300},{left,{10,20},right,right,right,wide,wide},{40,160,40,40}),QString("a\nb\ncode\n\nc\nd\n\ne"));
  // Under a heading in the middle of the page and above the right column.
  QCOMPARE(copied("h\n\na\nb\nc\n\nd\ne",{10,100,100,130,160,130,130,160},{{80,220},left,left,left,left,right,right,right},{200,60,60,60}),QString("h\n\na\nb\nc\n\ncode\nd\ne"));
 }
 // The sides come from the words, a word one pixel wide at the edge of the picture included, and only with a code.
 void theSidesOfALineAreThoseOfItsWords() {
  JobResult job;job.recognition.lines={{QRect(0,10,100,20),0},{QRect(0,60,1,20),1},{QRect(30,90,60,20),1}};
  const auto word=[&](const QString& text,const QRect& rect,int line){Word w;w.text=text;w.rect=rect;w.line=line;w.kept=true;job.recognition.words.append(w);};
  word("one",{10,10,30,20},0);word("two",{50,10,50,20},0);word("l",{0,60,1,20},1);word("three",{30,90,60,20},2);
  job.text=copiedText(job.recognition,&job.lineTops,&job.lineSides);
  QCOMPARE(job.text,QString("one two\n\nl\nthree"));QCOMPARE(job.lineTops,(QList<int>{10,60,60,90}));
  const QList<TextResult::Sides> sides{{10,99},{0,0},{0,0},{30,89}};QCOMPARE(job.lineSides,sides);
  QVERIFY(toTextResult(job,{}).lineSides.isEmpty());
  Code code;code.text=true;code.content="code";code.length=4;code.quad={QPoint(10,120),QPoint(40,120),QPoint(40,150),QPoint(10,150)};job.recognition.codes={code};
  QCOMPARE(toTextResult(job,{}).lineSides,sides);
 }
 // #3020: every column of this table has three or more words, like text set in columns. Its lines, its shaded rows
 // or its framed heading show that it is read across, and wrapped cells inside ruled or shaded rows stay whole.
 // Two windows with a picture, a border or a gap between them have none of those.
 void aRuledTableIsReadAcross_data() {
  QTest::addColumn<QString>("look");QTest::addColumn<bool>("across");
  QTest::newRow("lines between the rows")<<"lines"<<true;
  QTest::newRow("lines around every cell")<<"grid"<<true;
  QTest::newRow("every other row shaded")<<"shaded"<<true;
  QTest::newRow("two lines in the left cells")<<"lines wrapped"<<true;
  QTest::newRow("two lines in every cell but the heading")<<"lines wrapped both"<<true;
  QTest::newRow("every other row shaded, two lines in every cell")<<"shaded wrapped both"<<true;
  QTest::newRow("vertically centred cells with lines")<<"lines valign"<<true;
  QTest::newRow("booktabs rules around the heading and foot")<<"booktabs"<<true;
  QTest::newRow("shaded heading with no lines in the body")<<"header"<<true;
  QTest::newRow("nothing between the columns")<<"plain"<<false;
  QTest::newRow("two lines on the left and nothing between")<<"plain wrapped"<<false;
  QTest::newRow("a few lines on the page")<<"few"<<false;
  QTest::newRow("a picture between two windows")<<"picture"<<false;
  QTest::newRow("a window with lines beside another")<<"window"<<false;
  QTest::newRow("windows with lines and a gap between them")<<"windows"<<false;
  QTest::newRow("touching windows with shaded headings")<<"touching windows"<<false;
  QTest::newRow("borderless tiled windows with shaded headings")<<"borderless windows"<<false;
  QTest::newRow("a slow change of shade")<<"gradient"<<false;
 }
 void aRuledTableIsReadAcross() {
  QFETCH(QString,look);QFETCH(bool,across);
  const bool wrapped=look.contains("wrapped")||look.contains("valign");
  const int pitch=wrapped?70:43,count=wrapped?26:40,end=9+count*pitch;
  QList<Cell> cells;QStringList cellOrder;
  for(int i=0;i<count;++i){
   const int y=20+i*pitch;
   const QString l1=i==5?QStringLiteral("write to jane.doe@example.com row %1").arg(i):QStringLiteral("the left cell of row %1").arg(i);
   const QString l2=QStringLiteral("and more of the cell %1").arg(i);
   const QString r1=i==10?QStringLiteral("call 555-010-0199 on row %1").arg(i):QStringLiteral("what the right one says %1").arg(i);
   const QString r2=QStringLiteral("and more on the right %1").arg(i);
   const int ry=look.contains("valign")?y+13:y;
   cells.append({60,y,l1});
   cells.append({1060,ry,r1});
   if(wrapped)cells.append({60,y+26,l2});
   if(look.contains("both")&&i>0)cells.append({1060,y+26,r2});
   cellOrder.append(l1);
   if(wrapped)cellOrder.append(l2);
   cellOrder.append(r1);
   if(look.contains("both")&&i>0)cellOrder.append(r2);
  }
  std::stable_sort(cells.begin(),cells.end(),[](const Cell& a,const Cell& b){return a.y<b.y;});
  QImage page(2000,2000,QImage::Format_Grayscale8);page.fill(255);
  const auto fill=[&](const QRect& r,int shade){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=uchar(shade);};
  for(int i=0;i<count;++i){
   const int line=9+(i+1)*pitch;
   if(look.startsWith("lines")||look=="grid"||(look=="few"&&i%10==0))fill({40,line,1900,1},220);
   if(look.startsWith("shaded")&&i%2)fill({40,line-pitch,1900,pitch},246);
   if(look=="window"||look=="windows")fill({0,line,980,1},220);
   if(look=="windows")fill({1040,line,960,1},220);
  }
  if(look=="grid")for(const int x:{40,780,1940})fill({x,9,1,end-9},220);
  if(look=="booktabs"){fill({40,9,1900,1},180);fill({40,9+pitch,1900,1},180);fill({40,end,1900,1},180);}
  if(look=="header")fill({40,9,1900,pitch},235);
  if(look=="touching windows"){fill({0,9,980,pitch},235);fill({981,9,1019,pitch},235);fill({980,0,1,2000},180);}
  if(look=="borderless windows")fill({0,9,2000,pitch},235);
  if(look=="window")fill({980,0,1,2000},180);
  if(look=="windows")fill({980,0,60,2000},120);
  if(look=="picture")for(int y=0;y<2000;++y)for(int x=600;x<1000;++x)page.scanLine(y)[x]=uchar((x*7+y*13)%200);
  if(look=="gradient")for(int y=0;y<2000;++y)fill({0,y,2000,1},255-y/8);
  const auto now=read(page.size(),cells,true,-1,QStringLiteral("paddle"),page);
  const auto before=read(page.size(),cells,false,-1,QStringLiteral("paddle"),page);
  const auto lines=now.result.text.split('\n',Qt::SkipEmptyParts);
  QStringList rows,columns;
  for(const auto& cell:cells)rows.append(cell.text);
  for(const bool left:{true,false})for(const auto& cell:cells)if((cell.x==60)==left)columns.append(cell.text);
  const bool rowBanded=look.startsWith("lines")||look=="grid"||look.startsWith("shaded");
  QCOMPARE(lines,across?(rowBanded?cellOrder:rows):columns);
  // Row-banded tables measure gaps between bands consistently (no spurious blank lines after shorter right cells).
  if(across&&rowBanded)QCOMPARE(now.result.text,cellOrder.join('\n'));
  // Quick redact reads the same candidates, whatever the copied order is.
  QCOMPARE(plain(now.result.candidates),plain(before.result.candidates));
  QCOMPARE(now.marks,before.marks);
  QCOMPARE(now.marks,(QStringList{"email: jane.doe@example.com","phone: 555-010-0199"}));
 }
 // #3020: shaded section rows or midrules over unruled single-line rows keep row-by-row order inside each group,
 // for both narrow key/value property lists and wide multi-word tables.
 void groupedRowsUnderSectionHeadersStayRowByRow_data() {
  QTest::addColumn<bool>("wide");
  QTest::newRow("narrow key-value property list")<<false;
  QTest::newRow("wide multi-word grouped table")<<true;
 }
 void groupedRowsUnderSectionHeadersStayRowByRow() {
  QFETCH(bool,wide);
  const int pitch=43;
  QList<Cell> cells;QStringList expected;
  QImage page(2000,2000,QImage::Format_Grayscale8);page.fill(255);
  const auto fill=[&](const QRect& r,int shade){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=uchar(shade);};
  int row=0;
  for(int group=0;group<6;++group){
   const int hy=20+row*pitch;
   fill({40,hy-10,1900,pitch},235);
   const QString hl=QStringLiteral("Section %1 heading").arg(group),hr=wide?QStringLiteral("Summary of group %1").arg(group):QStringLiteral("Status");
   cells.append({60,hy,hl});cells.append({1060,hy,hr});
   expected.append(hl);expected.append(hr);
   ++row;
   for(int item=0;item<3;++item){
    const int y=20+row*pitch;
    const QString l=wide?QStringLiteral("the left label of item %1 %2").arg(group).arg(item):QStringLiteral("Property %1 %2").arg(group).arg(item);
    const QString r=wide?QStringLiteral("what the right column holds %1 %2").arg(group).arg(item):QStringLiteral("Val%1").arg(group*10+item);
    cells.append({60,y,l});cells.append({1060,y,r});
    expected.append(l);expected.append(r);
    ++row;
   }
  }
  const auto now=read(page.size(),cells,true,-1,QStringLiteral("paddle"),page);
  QCOMPARE(now.result.text.split('\n',Qt::SkipEmptyParts),expected);
 }
 // #3020 (R2-1): two-line wrapped cells with airy line spacing (pitch ~1.7x box height, as tight word boxes or
 // wide leading produce) still copy cell by cell because their inner gap is smaller than the cross-divider gap.
 void airyWrappedCellsStayWhole() {
  const int boxH=16,linePitch=27,rowPitch=76,count=12;
  QImage page(2000,1000,QImage::Format_Grayscale8);page.fill(255);
  for(int i=0;i<=count;++i){
   const int y=10+i*rowPitch;
   for(int x=40;x<1940;++x)page.scanLine(y)[x]=210;
  }
  Recognition job;QStringList expected;
  const auto addLine=[&](int x,int y,const QString& text){
   const int lineIdx=int(job.lines.size());
   const auto parts=text.split(' ');
   int cx=x;
   for(const auto& p:parts){
    Word w;w.text=p;w.rect=QRect(cx,y,int(p.size())*9,boxH);w.confidence=95;w.line=lineIdx;w.lineHeight=boxH;w.kept=true;
    job.words.append(w);cx+=w.rect.width()+8;
   }
   job.lines.append({QRect(x,y,cx-x,boxH),0});
  };
  for(int i=0;i<count;++i){
   const int y=24+i*rowPitch;
   const QString l1=QStringLiteral("left cell row %1 line one").arg(i);
   const QString l2=QStringLiteral("left cell row %1 line two").arg(i);
   const QString r1=QStringLiteral("right cell row %1 line one").arg(i);
   const QString r2=QStringLiteral("right cell row %1 line two").arg(i);
   // Engine row order interleaves left and right lines at the same y.
   addLine(60,y,l1);addLine(1060,y,r1);
   addLine(60,y+linePitch,l2);addLine(1060,y+linePitch,r2);
   expected<<l1<<l2<<r1<<r2;
  }
  const QList<QRect> panels{QRect(40,0,900,count*rowPitch+20),QRect(1040,0,900,count*rowPitch+20)};
  const auto text=copiedText(inPanelOrder(job,panels,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())}));
  QCOMPARE(text.split('\n',Qt::SkipEmptyParts),expected);
 }
 // #3020: a row-spanning merged cell in column 1 (whose adjacent gap has no rule across its middle) stays whole,
 // even when rules between columns 2 and 3 divide the rows beside it.
 void mergedCellSpanningRowsStaysWhole() {
  const int pitch=55,count=8;
  QList<Cell> cells;QStringList expected;
  QImage page(2100,600,QImage::Format_Grayscale8);page.fill(255);
  const auto fill=[&](const QRect& r,int shade){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=uchar(shade);};
  for(int i=0;i<=count;++i){
   const int y=10+i*pitch;
   // Rows 2..4 are merged in column 1: no horizontal rule across gap 1 at dividers 3 and 4, only across gap 2.
   if(i==3||i==4)fill({700,y,1360,1},200);
   else fill({40,y,2020,1},200);
  }
  for(const int x:{40,700,1400,2060})fill({x,10,1,count*pitch},200);
  for(int i=0;i<count;++i){
   const int y=22+i*pitch;
   if(i!=3&&i!=4){
    const QString c0=QStringLiteral("col one row %1 text").arg(i);
    cells.append({60,y,c0});
    expected.append(c0);
    if(i==2){
     const QString m1=QStringLiteral("merged cell line two"),m2=QStringLiteral("merged cell line three");
     cells.append({60,y+pitch,m1});cells.append({60,y+2*pitch,m2});
     expected.append(m1);expected.append(m2);
    }
   }
   const QString c1=QStringLiteral("col two row %1 text").arg(i),c2=QStringLiteral("col three row %1 text").arg(i);
   cells.append({760,y,c1});cells.append({1460,y,c2});
   expected.append(c1);expected.append(c2);
  }
  std::stable_sort(cells.begin(),cells.end(),[](const Cell& a,const Cell& b){return a.y<b.y;});
  const auto job=RowEngine(cells,QFontMetrics(font())).recognize({}).recognition;
  const QList<QRect> panels{QRect(50,15,630,count*pitch),QRect(750,15,630,count*pitch),QRect(1450,15,600,count*pitch)};
  const auto lines=copiedText(inPanelOrder(job,panels,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())})).split('\n',Qt::SkipEmptyParts);
  QCOMPARE(lines,expected);
 }
 // One long cell in each column, on rows far apart, and no upright strip of the table is empty.
 void longCellsDoNotHideTheLinesOfATable() {
  QList<Cell> cells;QStringList rows;QImage page(1400,600,QImage::Format_Grayscale8);page.fill(255);
  for(int i=0;i<12;++i){
   cells.append({40,10+i*43,i==0?QStringLiteral("a left cell with many more words in it than all of the others have"):QStringLiteral("the left cell of row %1").arg(i)});
   cells.append({i==9?600:900,10+i*43,QStringLiteral("what the right one says %1").arg(i)});
   for(int x=0;x<1400;++x)page.scanLine(42+i*43)[x]=220;
  }
  QVERIFY(40+QFontMetrics(font()).horizontalAdvance(cells[0].text)>600);
  const auto job=RowEngine(cells,QFontMetrics(font())).recognize({}).recognition;const QList<QRect> panels{QRect(40,0,560,560),QRect(600,0,760,560)};
  const auto lines=[&](const GreyView& image){return copiedText(inPanelOrder(job,panels,image)).split('\n',Qt::SkipEmptyParts);};
  for(const auto& cell:cells)rows.append(cell.text);
  QCOMPARE(lines({page.constBits(),page.width(),page.height(),int(page.bytesPerLine())}),rows);QVERIFY(lines({})!=rows);
 }
 // #3020: on a 3-column grid table, a short header's vertical rule can split columns 2 and 3 horizontally into
 // stacked sub-panels (header, top rows, bottom rows) while column 1 stays whole. The whole table still copies
 // row by row, cell by cell, while an unrelated panel below the table stays apart.
 void stackedSubPanelsInAGridTableStayInRowOrder() {
  const int pitch=70,count=10;
  QList<Cell> cells;QStringList expected;
  const auto addRow=[&](int i){
   const int y=20+i*pitch;
   const QString c0a=i==0?QStringLiteral("Column One Heading"):QStringLiteral("row %1 col one first line").arg(i);
   const QString c0b=QStringLiteral("row %1 col one second line").arg(i);
   const QString c1a=i==0?QStringLiteral("Column Two Heading"):QStringLiteral("row %1 col two first line").arg(i);
   const QString c1b=QStringLiteral("row %1 col two second line").arg(i);
   const QString c2a=i==0?QStringLiteral("Column Three Heading"):QStringLiteral("row %1 col three first line").arg(i);
   const QString c2b=QStringLiteral("row %1 col three second line").arg(i);
   cells.append({60,y,c0a});cells.append({760,y,c1a});cells.append({1460,y,c2a});
   if(i>0){cells.append({60,y+26,c0b});cells.append({760,y+26,c1b});cells.append({1460,y+26,c2b});}
   expected.append(c0a);if(i>0)expected.append(c0b);
   expected.append(c1a);if(i>0)expected.append(c1b);
   expected.append(c2a);if(i>0)expected.append(c2b);
  };
  for(int i=0;i<count;++i)addRow(i);
  const QString footnote=QStringLiteral("Footnote below column two stays separate");
  cells.append({760,count*pitch+80,footnote});
  expected.append(footnote);
  std::stable_sort(cells.begin(),cells.end(),[](const Cell& a,const Cell& b){return a.y<b.y;});
  QImage page(2100,900,QImage::Format_Grayscale8);page.fill(24);
  const auto fill=[&](const QRect& r,int shade){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=uchar(shade);};
  for(int i=0;i<=count;++i)fill({40,10+i*pitch,2020,1},90);
  for(const int x:{40,700,1400,2060})fill({x,10,1,count*pitch},90);
  const auto job=RowEngine(cells,QFontMetrics(font())).recognize({}).recognition;
  // Column 1 is one panel; columns 2 and 3 are each split into header (row 0), top (rows 1..6) and bottom (rows 7..9),
  // plus an unrelated footnote panel below column 2 outside the table's vertical range.
  const QList<QRect> panels{
   QRect(50,15,630,720),
   QRect(750,15,630,50),QRect(1450,15,600,50),
   QRect(750,85,630,415),QRect(1450,85,600,415),
   QRect(750,505,630,225),QRect(1450,505,600,225),
   QRect(750,count*pitch+75,630,40),
  };
  const auto text=copiedText(inPanelOrder(job,panels,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())}));
  QCOMPARE(text.split('\n',Qt::SkipEmptyParts),expected);
  // The footnote stayed a separate panel (preceded by a blank line after the table).
  QVERIFY(text.endsWith(QStringLiteral("\n\n")+footnote));
 }
 // #3098: the two are nearly the same shape. In a number, an O that the model found hardly likelier than a 0 is a 0.
 void anUncertainOInANumberIsAZero_data() {
  QTest::addColumn<QString>("read");QTest::addColumn<float>("letter");QTest::addColumn<float>("zero");QTest::addColumn<QString>("word");
  QTest::newRow("first in a number")<<"O08"<<0.503f<<0.489f<<"008";
  QTest::newRow("last in a number")<<"01O"<<0.521f<<0.475f<<"010";
  QTest::newRow("in a date")<<"2026-O1-08"<<0.6f<<0.35f<<"2026-01-08";
  QTest::newRow("an O the model is sure of")<<"O365"<<0.9f<<0.08f<<"O365";
  QTest::newRow("beside another letter")<<"RO08"<<0.503f<<0.489f<<"RO08";
  QTest::newRow("alone")<<"O"<<0.503f<<0.489f<<"O";
 }
 void anUncertainOInANumberIsAZero() {
  QFETCH(QString,read);QFETCH(float,letter);QFETCH(float,zero);QFETCH(QString,word);
  const QStringList vocab{"","0","1","2","3","5","6","8","O","R","-"};const int classes=int(vocab.size());
  // Each character over two steps, the first a weaker one, and a blank step after it; then the same as logits.
  for(const bool logits:{false,true}){
   std::vector<float> steps;
   for(const QChar c:read)for(const float strength:{0.5f,1.0f,0.0f}){
    std::vector<float> row(size_t(classes),0.0f);const int at=int(vocab.indexOf(QString(c)));
    if(strength==0)row[0]=0.99f;
    // The weaker step says the opposite: the stronger one decides.
    else if(c=='O'&&strength<1){row[size_t(at)]=0.3f;row[1]=letter<=2*zero?0.02f:0.25f;}
    else if(c=='O'){row[size_t(at)]=letter;row[1]=zero;}
    else row[size_t(at)]=0.98f*strength;
    // The model's probabilities add up to 1: the other characters share the rest.
    float rest=1;int others=0;for(const float v:row){rest-=v;others+=v==0;}for(float& v:row)if(v==0)v=rest/float(others);
    for(const float v:row)steps.push_back(logits?std::log(std::max(v,1e-6f)):v);
   }
   const int count=int(read.size())*3;
   const auto spans=paddle::tokensToCropSpans(paddle::decodeCtcGreedy(steps.data(),count,classes,vocab),count,count*8,count*8,count*8,0);
   const auto words=paddle::sliceSpanWords(spans,QRect(0,0,count*8,48),QSize(count*8,48),0,0);
   QCOMPARE(words.size(),1);QCOMPARE(words.first().text,word);
  }
 }
 // The pale text of a white field differs from the bar around the field by less than from the field.
 void paleTextInAFieldIsCopied_data() {
  QTest::addColumn<int>("bar");QTest::addColumn<int>("ink");QTest::addColumn<int>("edge");
  QTest::newRow("grey bar")<<225<<195<<195;
  QTest::newRow("grey bar, letters with soft edges")<<225<<195<<225;
  QTest::newRow("bar in nearly the field's shade")<<240<<212<<212;
 }
 void paleTextInAFieldIsCopied() {
  QFETCH(int,bar);QFETCH(int,ink);QFETCH(int,edge);
  QImage page(200,60,QImage::Format_Grayscale8);page.fill(bar);
  const auto fill=[&](const QRect& r,int shade){for(int y=r.top();y<=r.bottom();++y)for(int x=r.left();x<=r.right();++x)page.scanLine(y)[x]=uchar(shade);};
  fill({10,20,100,12},255);for(int x=20;x<60;x+=6){fill({x,22,3,8},edge);fill({x+1,22,1,8},ink);}
  Recognition job;job.lines={{QRect(18,20,44,12)}};
  Word word;word.text=QStringLiteral("Search");word.rect=job.lines[0].rect;word.confidence=90;word.lineHeight=12;job.words={word};
  applyCopyFilter(job,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},{});
  QCOMPARE(copiedText(job),word.text);
 }
 // #3122: detection broke "Row 00148 column 000888" at its spaces, and "Row" read alone came out as "RoW".
 void thePiecesOfALineAreReadTogether() {
  const auto boxes=[](std::initializer_list<QRect> rects){QList<PaddleBox> list;for(const auto& r:rects)list.append({r,0.9f});paddle::sortReadingOrder(list);paddle::joinLinePieces(list);QList<QRect> out;for(const auto& b:list)out.append(b.rect);return out;};
  // Three pieces: the first two overlap, the third starts a space later. The next line is its own.
  QCOMPARE(boxes({{885,148,84,17},{967,149,56,15},{1028,147,188,18},{885,168,331,18}}),(QList<QRect>{{885,147,331,18},{885,168,331,18}}));
  // Two columns, two buttons, and a heading beside small print stay apart.
  const QList<QRect> apart{{8,10,330,18},{362,10,330,18}},buttons{{8,40,60,18},{78,40,60,18}},sizes{{8,80,120,40},{130,95,90,16}};
  for(const auto& row:{apart,buttons,sizes})QCOMPARE(boxes({row[0],row[1]}),row);
 }
 // #3116: of a page read in rows of tiles, only the lines that end above the next row are complete.
 void aLineThatReachesTheNextTilesWaits() {
  QList<PaddleBox> list;for(const auto& r:{QRect(400,190,100,20),QRect(10,100,300,20),QRect(10,186,300,20),QRect(10,150,300,20)})list.append({r,0.9f});
  QCOMPARE(paddle::sortReadingOrder(list,205),2);QCOMPARE(list[2].rect,QRect(10,186,300,20));QCOMPARE(list[3].rect,QRect(400,190,100,20));
  QCOMPARE(paddle::sortReadingOrder(list),4);
 }
 // #2876: a large page is searched for codes in tiles. A code on the edges of tiles or larger than one is found once, and
 // two equal ones side by side are two. After its time nothing more is searched.
 void codesOnALargePageAreFoundOnce() {
  QImage page(3000,2000,QImage::Format_Grayscale8);page.fill(255);QList<QPoint> written;
  const auto paint=[&](const QByteArray& text,int left,int top,int module){
   qr::Matrix code;QVERIFY(!qr::encode(text,code));for(int y=0;y<code.size*module;++y)for(int x=0;x<code.size*module;++x)if(code.dark(x/module,y/module))page.setPixel(left+x,top+y,qRgb(0,0,0));
   written.append({left+code.size*module/2,top+code.size*module/2});
  };
  paint("https://example.invalid/twice",300,60,4);paint("https://example.invalid/twice",460,60,4);paint("https://example.invalid/corner",900,900,8);paint("https://example.invalid/large",1500,500,48);
  const GreyView view{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())};bool cut=true;
  const auto codes=readCodes(view,std::chrono::steady_clock::time_point::max(),cut);QVERIFY(!cut);QCOMPARE(codes.size(),4);
  for(const auto& point:written)QCOMPARE(std::count_if(codes.begin(),codes.end(),[&](const Code& c){return (c.centre()-point).manhattanLength()<20;}),1);
  QVERIFY(readCodes(view,std::chrono::steady_clock::now(),cut).isEmpty());QVERIFY(cut);
 }
 // #2876: ZXing works out a turned code's corners, and one can fall past the edge of the page. The contract refuses such a
 // result, and the text is lost with it.
 void cornersOfACodeStayOnThePage_data() {
  QTest::addColumn<QSize>("size");QTest::newRow("whole")<<QSize(601,601);QTest::newRow("in tiles")<<QSize(2501,1301);
 }
 void cornersOfACodeStayOnThePage() {
  QFETCH(QSize,size);qr::Matrix code;QVERIFY(!qr::encode("https://example.invalid/edge",code));int read=0;
  // The last two pixels of the code are cut off, as in a tight selection.
  for(int turn=5;turn<90;turn+=5){
   QImage page(size,QImage::Format_Grayscale8);page.fill(255);const double angle=turn*M_PI/180,side=code.size*6,half=side/2*(std::cos(angle)+std::sin(angle))-2;
   {QPainter painter(&page);painter.setRenderHint(QPainter::Antialiasing);painter.translate(size.width()-half,size.height()-half);painter.rotate(turn);painter.translate(-side/2,-side/2);
    for(int y=0;y<code.size;++y)for(int x=0;x<code.size;++x)if(code.dark(x,y))painter.fillRect(x*6,y*6,6,6,Qt::black);}
   bool cut=false;const auto codes=readCodes({page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},std::chrono::steady_clock::time_point::max(),cut);
   read+=codes.size()==1;for(const auto& found:codes)for(const auto& corner:found.quad)QVERIFY2(corner.x()>=0&&corner.y()>=0&&corner.x()<=size.width()&&corner.y()<=size.height(),qPrintable(QStringLiteral("%1 degrees: %2,%3").arg(turn).arg(corner.x()).arg(corner.y())));
  }
  QVERIFY2(read>=12,qPrintable(QString::number(read)));
 }
 // #2876: two equal codes on their points, side by side at a slant: the boxes around them overlap, the codes do not.
 void equalCodesAtASlantAreTwo() {
  qr::Matrix code;QVERIFY(!qr::encode("https://example.invalid/slant",code));const int side=code.size*6;
  QImage page(2000,1500,QImage::Format_Grayscale8);page.fill(255);
  {QPainter painter(&page);painter.setRenderHint(QPainter::Antialiasing);painter.translate(600,400);painter.rotate(45);
   for(const int left:{0,side+48})for(int y=0;y<code.size;++y)for(int x=0;x<code.size;++x)if(code.dark(x,y))painter.fillRect(left+x*6,y*6,6,6,Qt::black);}
  bool cut=true;QCOMPARE(readCodes({page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},std::chrono::steady_clock::time_point::max(),cut).size(),2);
  // A strip one pixel high has no half size.
  const QByteArray strip(2600000,char(255));cut=true;QVERIFY(readCodes({reinterpret_cast<const uint8_t*>(strip.constData()),2600000,1,2600000},std::chrono::steady_clock::time_point::max(),cut).isEmpty());QVERIFY(!cut);
 }
 // #2876: a search for codes that ran out of time costs no word of a second read, which Quick redact works with.
 void secondReadsStayWhenTheCodesAreCut() {
  JobResult job;job.truncated=true;Word first;first.text="first";first.rect=QRect(10,10,50,20);Word again=first;again.text="again";again.kept=false;again.reread=true;job.recognition.words={first,again};
  JobOptions options;options.candidates=true;const auto result=toTextResult(job,options);
  QVERIFY(result.truncated);QCOMPARE(result.candidates.size(),2);QCOMPARE(result.candidates.last().text,QStringLiteral("again"));
 }
 // #3778: standalone and punctuated currency and amount signs stay in copied text at high confidence,
 // while low-confidence specks and icon-produced symbols stay out.
 void standaloneCurrencyAndAmountSignsStayCopied_data() {
  QTest::addColumn<QString>("text");QTest::addColumn<float>("confidence");QTest::addColumn<bool>("copied");
  QTest::newRow("euro sign")<<QStringLiteral("€")<<95.0f<<true;
  QTest::newRow("pound sign")<<QStringLiteral("£")<<92.0f<<true;
  QTest::newRow("yen sign")<<QStringLiteral("¥")<<90.0f<<true;
  QTest::newRow("rupee sign")<<QStringLiteral("₹")<<95.0f<<true;
  QTest::newRow("won sign")<<QStringLiteral("₩")<<90.0f<<true;
  QTest::newRow("ruble sign")<<QStringLiteral("₽")<<90.0f<<true;
  QTest::newRow("cent sign")<<QStringLiteral("¢")<<90.0f<<true;
  QTest::newRow("section sign")<<QStringLiteral("§")<<92.0f<<true;
  QTest::newRow("degree sign")<<QStringLiteral("°")<<87.0f<<true;
  QTest::newRow("per mille sign")<<QStringLiteral("‰")<<90.0f<<true;
  QTest::newRow("wrapped euro header")<<QStringLiteral("(€)")<<95.0f<<true;
  QTest::newRow("euro with period")<<QStringLiteral("€.")<<92.0f<<true;
  QTest::newRow("euro with comma")<<QStringLiteral("€,")<<95.0f<<true;
  QTest::newRow("low-confidence euro speck")<<QStringLiteral("€")<<67.0f<<false;
  QTest::newRow("low-confidence yen speck")<<QStringLiteral("￥")<<60.0f<<false;
  QTest::newRow("low-confidence icon euro paren")<<QStringLiteral("€)")<<80.0f<<false;
  QTest::newRow("low-confidence icon degree paren")<<QStringLiteral("(°)")<<0.0f<<false;
  QTest::newRow("low-confidence icon pound noise")<<QStringLiteral("£#|")<<32.0f<<false;
  QTest::newRow("copyright icon noise")<<QStringLiteral("©")<<95.0f<<false;
  QTest::newRow("registered icon noise")<<QStringLiteral("(®)")<<95.0f<<false;
  QTest::newRow("close-button multiplication sign")<<QStringLiteral("×")<<95.0f<<false;
  QTest::newRow("em-dash rule noise")<<QStringLiteral("——")<<95.0f<<false;
  QTest::newRow("double dollar code token keeps code rule")<<QStringLiteral("$$")<<60.0f<<true;
 }
 void standaloneCurrencyAndAmountSignsStayCopied() {
  QFETCH(QString,text);QFETCH(float,confidence);QFETCH(bool,copied);
  QImage page(240,60,QImage::Format_Grayscale8);page.fill(255);
  for(int y=16;y<36;++y)for(int x=24;x<48;++x)if((x+y)%2==0)page.scanLine(y)[x]=0;
  for(int y=16;y<36;++y)for(int x=64;x<140;++x)if((x+y)%2==0)page.scanLine(y)[x]=0;
  Recognition job;job.lines={{QRect(20,14,130,24)}};
  Word sym;sym.text=text;sym.rect=QRect(24,16,24,20);sym.confidence=confidence;sym.line=0;sym.lineHeight=24;
  Word num;num.text=QStringLiteral("480.00");num.rect=QRect(64,16,76,20);num.confidence=96;num.line=0;num.lineHeight=24;
  job.words={sym,num};
  applyCopyFilter(job,{page.constBits(),page.width(),page.height(),int(page.bytesPerLine())},{});
  QCOMPARE(copiedText(job),copied?text+QStringLiteral(" 480.00"):QStringLiteral("480.00"));
 }
 // #3783: fullwidth ASCII punctuation on non-CJK lines folds to plain ASCII,
 // while CJK/Korean lines, fullwidth digits/letters, currency signs and paired
 // regex examples such as "[:：]" stay untouched.
 void fullwidthPunctuationFoldsOnlyOutsideEastAsianLines_data() {
  QTest::addColumn<QString>("input");QTest::addColumn<QString>("expected");
  QTest::newRow("yaml fullwidth colon")<<QStringLiteral("bind_ip：10.44.12.8")<<QStringLiteral("bind_ip:10.44.12.8");
  QTest::newRow("shell prompt fullwidth colon")<<QStringLiteral("emil@buildbox：~$")<<QStringLiteral("emil@buildbox:~$");
  QTest::newRow("double fullwidth colon")<<QStringLiteral("std：：string")<<QStringLiteral("std::string");
  QTest::newRow("mismatched fullwidth closing paren")<<QStringLiteral("from(）")<<QStringLiteral("from()");
  QTest::newRow("fullwidth comma in identifiers")<<QStringLiteral("foo，bar")<<QStringLiteral("foo,bar");
  QTest::newRow("paired ascii and fullwidth colon regex")<<QStringLiteral("[:：]")<<QStringLiteral("[:：]");
  QTest::newRow("paired fullwidth then ascii colon")<<QStringLiteral("[：:]")<<QStringLiteral("[：:]");
  QTest::newRow("fullwidth digit stays intact")<<QStringLiteral("０")<<QStringLiteral("０");
  QTest::newRow("fullwidth yen currency sign stays intact")<<QStringLiteral("￥12,500")<<QStringLiteral("￥12,500");
  QTest::newRow("japanese line keeps fullwidth colon")<<QStringLiteral("日本語：テスト")<<QStringLiteral("日本語：テスト");
  QTest::newRow("chinese line with ascii token keeps fullwidth colon")<<QStringLiteral("密码：Gw40TBxu")<<QStringLiteral("密码：Gw40TBxu");
  QTest::newRow("korean line keeps fullwidth parens")<<QStringLiteral("한국어（테스트）")<<QStringLiteral("한국어（테스트）");
  QTest::newRow("european accented text stays intact")<<QStringLiteral("Müller：François")<<QStringLiteral("Müller:François");
 }
 void fullwidthPunctuationFoldsOnlyOutsideEastAsianLines() {
  QFETCH(QString,input);QFETCH(QString,expected);
  QList<PaddleSpanToken> spans;
  double x=0;
  for(const QChar c:input){
   spans.append({QString(c),0.96f,x,x+10.0,10.0,false});
   x+=10.0;
  }
  const int w=std::max(10,int(x));
  const auto words=paddle::sliceSpanWords(spans,QRect(0,0,w,20),QSize(w,20),0,0.0f);
  QCOMPARE(words.size(),1);
  QCOMPARE(words.first().text,expected);
  QCOMPARE(words.first().symbols.size(),expected.size());
 }
 // #3116: when the time runs out on a large page, the result is its text from the top, without holes.
 void aCutLargePageKeepsItsTop() {
  if(!OrtRuntime::shared().available()){if(qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT")==1)QFAIL("ONNX Runtime is required here");QSKIP("no compatible ONNX Runtime on this host");}
  QImage page(1200,3600,QImage::Format_Grayscale8);page.fill(255);QStringList written;
  {QPainter painter(&page);painter.setFont(font());for(int y=30;y<3580;y+=60){written.append(QString::number(1000+written.size()*7));painter.drawText(40,y,"Line "+written.last());}}
  const int folder=::open(PUTGD_PADDLE_PACK_DIR,O_RDONLY|O_DIRECTORY|O_CLOEXEC);QVERIFY(folder>=0);const auto shut=qScopeGuard([&]{::close(folder);});
  JobOptions options;options.budgetMs=600000;const QList<Quad> codes;const Profile profile;
  const auto numbers=[&](int cutAtTile){
   BackendInput input;input.image={page.constBits(),page.width(),page.height(),int(page.bytesPerLine())};input.options=&options;input.codes=&codes;input.profile=&profile;input.startedAt=std::chrono::steady_clock::now();
   int tile=0;PaddleOptions::TestHooks hooks;hooks.onBeforeDetRun=[&](const std::atomic<bool>*){if(++tile==cutAtTile)input.startedAt-=std::chrono::hours(1);};
   PaddleOptions paddle;paddle.modelDirFd=folder;paddle.byRowsPixels=0;paddle.testHooks=&hooks;const auto out=PaddleEngine(paddle).recognize(input);
   QStringList read;for(const auto& word:out.recognition.words)for(const auto& number:written)if(word.text==number)read.append(number);
   return std::tuple(out.error,out.truncated,read);
  };
  QCOMPARE(numbers(0),std::tuple(QString(),false,written));
  const auto [error,truncated,top]=numbers(5);QCOMPARE(error,QString());QVERIFY(truncated);
  QVERIFY2(top.size()>=20&&top.size()<written.size(),qPrintable(QString::number(top.size())));QCOMPARE(top,written.first(top.size()));
 }
};
QTEST_MAIN(TextOrder)
#include "test_text_order.moc"
