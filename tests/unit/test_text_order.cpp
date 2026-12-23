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
Read read(const QSize& size,const QList<Cell>& cells,bool panels,int rows=-1,const QString& engine=QStringLiteral("paddle")) {
 const QFontMetrics metrics(font());QImage page(size,QImage::Format_Grayscale8);page.fill(255);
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
  lines=copiedText(inPanelOrder(backend.recognize({}).recognition,{QRect(40,0,360,1850),QRect(390,0,1290,1850),QRect(1670,0,300,1850)})).split('\n');lines.removeAll(QString());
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
