// putgd-ocr's engine-free rules (#1428) whose failure would be silent: code
// areas blanked before recognition, band seams that lose or double no line,
// strips cut between lines and joined in page order, faint lines read again (#1894) in each
// window of a screen grown past its trimmed text (#1912), uncertain tokens' lines read again (#1911)
// in their run of text only (#1929), the faster CPUs of a machine of mixed cores (#1929), the input limit, and
// emoji (#1748) put in place of what Tesseract made of them but never over
// confident letters, and (#1981) the garbled lines whose script is detected and read again.
// The contract's own tests cover the character filter.
// Synthetic data only: the emoji are drawn from the built-in templates.
#include "ocr/Cores.h"
#include "ocr/Layout.h"
#include "ocr/Script.h"
#include "ocr/Words.h"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>
#include <iterator>

using namespace putgd::ocr;
namespace {
// A colour image of `width` x `height` on `background`, with templates drawn
// into it (nearest pixel from the template's side x side ink box).
struct Rgb { int r=255,g=255,b=255; };
struct Canvas {
 int width=0,height=0;QByteArray rgb;
 Canvas(int w,int h,Rgb background):width(w),height(h),rgb(QByteArray(w*h*3,'\0')){
  for(int i=0;i<w*h;++i){rgb[3*i]=char(background.r);rgb[3*i+1]=char(background.g);rgb[3*i+2]=char(background.b);}
 }
 void draw(const EmojiTemplates& t,int index,const QRect& at){
  const int side=t.side();const uint8_t* p=t.pixels(index);
  for(int y=0;y<at.height();++y)for(int x=0;x<at.width();++x){
   const uint8_t* q=p+4*((y*side/at.height())*side+x*side/at.width());
   char* o=rgb.data()+3*((at.y()+y)*width+at.x()+x);
   for(int c=0;c<3;++c)o[c]=char(q[c]+(255-q[3])*uchar(o[c])/255);
  }
 }
 ColourView view()const{return {reinterpret_cast<const uint8_t*>(rgb.constData()),width,height,width*3,{}};}
};
int find(const EmojiTemplates& t,const QString& text,int style=0){for(int i=0;i<t.count();++i)if(t.text(i)==text&&t.style(i)==style)return i;return -1;}
// A word whose characters each have a box, as Tesseract gives them; the
// character at `unsure` (what it made of an emoji) has a low confidence.
Word word(const QString& text,const QList<QRect>& boxes,float confidence,int unsure=-1){
 Word w;w.text=text;w.confidence=confidence;w.lineHeight=24;w.rect=boxes.first();
 for(int i=0;i<boxes.size();++i){w.symbols.append({boxes[i],i==unsure?30.f:confidence,1});w.rect=w.rect.united(boxes[i]);}
 return w;
}
QString recognized(Recognition job,const ColourView& colour){
 placeEmoji(job,findEmoji(colour,EmojiTemplates::builtIn()).hits);
 return copiedText(job);
}
Profile lines(int width,int height,int lineHeight,int gap){
 Profile p;p.lineHeight=lineHeight;p.rowInk.fill(0,height);
 for(int y=0;y<height;++y)if(gap==0||(y%(lineHeight+gap))<lineHeight)p.rowInk[y]=width/4;
 return p;
}
struct CustomTemplateSpec {
 QByteArray text;
 uint8_t style=0;
 uint16_t aspect1024=1024;
 uint8_t colour255=255;
 bool shape=false;
 std::vector<uint8_t> coarse; // coarseSide * coarseSide * 4 premultiplied RGBA
 std::vector<uint8_t> full;   // side * side * 4 premultiplied RGBA
};
QByteArray buildCustomTemplates(int side,int coarseSide,const std::vector<CustomTemplateSpec>& specs){
 const auto putU32=[](QByteArray& out,uint32_t v){
  out.append(char(v&0xFF));out.append(char((v>>8)&0xFF));out.append(char((v>>16)&0xFF));out.append(char((v>>24)&0xFF));
 };
 const auto putU16=[](QByteArray& out,uint16_t v){
  out.append(char(v&0xFF));out.append(char((v>>8)&0xFF));
 };
 QByteArray strings;
 std::vector<uint32_t> strOffsets;
 for(const auto& s:specs){strOffsets.push_back(uint32_t(strings.size()));strings.append(s.text);}
 const uint32_t count=uint32_t(specs.size());
 const uint32_t stringOffset=48u+12u*count;
 const uint32_t stringBytes=uint32_t(strings.size());
 const uint32_t coarseOffset=stringOffset+stringBytes;
 const uint32_t pixelOffset=coarseOffset+count*uint32_t(coarseSide*coarseSide*4);
 QByteArray out;
 out.append("PGEM",4);
 putU32(out,1);putU32(out,count);putU32(out,uint32_t(side));putU32(out,uint32_t(coarseSide));
 putU32(out,stringOffset);putU32(out,stringBytes);putU32(out,coarseOffset);putU32(out,pixelOffset);
 putU32(out,0);putU32(out,0);putU32(out,0);
 for(size_t i=0;i<specs.size();++i){
  const auto& s=specs[i];
  putU32(out,strOffsets[i]);
  out.append(char(s.text.size()));
  out.append(char(s.style));
  putU16(out,s.aspect1024);
  out.append(char(s.colour255));
  out.append(char(s.shape?1:0));
  putU16(out,0);
 }
 out.append(strings);
 for(const auto& s:specs)out.append(reinterpret_cast<const char*>(s.coarse.data()),qsizetype(s.coarse.size()));
 for(const auto& s:specs)out.append(reinterpret_cast<const char*>(s.full.data()),qsizetype(s.full.size()));
 return out;
}
}
class OcrLogic final:public QObject {
 Q_OBJECT
private slots:
 // #1981: which lines count as garbled, when a job triggers, and the keep
 // rule. A Latin page that triggers pays for OSD; one that does not, nothing.
 void scriptCheckTriggersOnGarbledLinesOnly() {
  const auto page=[](const QList<QList<std::pair<QString,float>>>& lines){
   Recognition job;int y=0;
   for(int l=0;l<lines.size();++l){
    job.lines.append({QRect(0,y,800,20),0,0,false});int x=0;
    for(const auto& [text,confidence]:lines[l]){Word w;w.text=text;w.rect=QRect(x,y,int(text.size())*10,20);w.confidence=confidence;w.line=l;w.lineHeight=20;job.words.append(w);x+=int(text.size())*10+10;}
    y+=30;
   }
   return job;
  };
  const QList<std::pair<QString,float>> garbage{{"Bmupe",31},{"SkoHomuKa",28},{"O6wectBo",22},{"Hayka",40}};
  const QList<std::pair<QString,float>> english{{"Watch",92},{"Live",95},{"Subscribe",90},{"today",88}};
  // Two garbled lines of four holding half the words: it triggers.
  auto job=page({garbage,english,garbage,english});
  auto segs=garbledSegments(job);
  QCOMPARE(segs.size(),qsizetype(2));QCOMPARE(segs[0].first,0);QCOMPARE(segs[0].last,4);QCOMPARE(segs[1].line,2);
  // One garbled line is not enough, however many words it holds.
  QVERIFY(garbledSegments(page({garbage,english})).isEmpty());
  // Under a quarter of the words: no trigger.
  QVERIFY(garbledSegments(page({garbage,english,garbage,english,english,english,english,english,english})).isEmpty());
  // Confident words, or fewer than three with a Latin letter, are not garbled.
  const QList<std::pair<QString,float>> sure{{"Bmupe",71},{"SkoHomuKa",68},{"O6wectBo",62}};
  const QList<std::pair<QString,float>> digits{{"12",20},{"34",21},{"Ab",30},{"Cd",30}};
  QVERIFY(garbledSegments(page({sure,sure,english})).isEmpty());
  QVERIFY(garbledSegments(page({digits,digits})).isEmpty());
  // A gap of three word heights splits a line into segments.
  auto wide=page({garbage});wide.words[2].rect.moveLeft(wide.words[1].rect.right()+61);wide.words[3].rect.moveLeft(wide.words[2].rect.right()+10);
  QCOMPARE(lineSegments(wide).size(),qsizetype(2));
  // The keep rule: 15 points or more.
  QVERIFY(keepReread(30,45));QVERIFY(!keepReread(30,44.9));QVERIFY(!keepReread(60,40));
  QCOMPARE(languageForScript("Han"),QStringLiteral("chi_sim"));QCOMPARE(languageForScript("Cyrillic"),QStringLiteral("rus"));
  QCOMPARE(languageForScript("Hangul"),QStringLiteral("kor"));QCOMPARE(languageForScript("Katakana"),QStringLiteral("jpn"));
  QVERIFY(languageForScript("Latin").isEmpty());QVERIFY(languageForScript("").isEmpty());QVERIFY(languageForScript("Fraktur").isEmpty());
  const QList<std::pair<const char*,const char*>> mapped{{"Han","chi_sim"},{"Japanese","jpn"},{"Hiragana","jpn"},{"Hangul","kor"},{"Cyrillic","rus"},{"Arabic","ara"},{"Hebrew","heb"},{"Devanagari","hin"},{"Thai","tha"},{"Greek","ell"}};
  for(const auto& [script,language]:mapped)QCOMPARE(languageForScript(script),QString::fromLatin1(language));
  // The verdict counts only segments that gave words in both readings, and
  // replaces only those: one that read nothing keeps its first words (Sol S2 on #1986).
  const QList<SegmentReading> readings{{true,30*4,80*3,4,3},{true,40*4,0,4,0},{false,20*3,0,3,0},{true,90*4,92*4,4,4}};
  auto d=decideGarbled(readings,{0,1,2});
  QVERIFY(d.keep);QCOMPARE(d.before,30.0);QCOMPARE(d.after,80.0);QCOMPARE(d.take,(QList<bool>{true,false,false}));
  QVERIFY(!decideGarbled({{true,40*4,50*4,4,4},{true,30*4,0,4,0}},{0,1}).keep);
  QVERIFY(decideGarbled({{true,0,0,0,0}},{0}).take==QList<bool>{false});
  // A replaced line keeps its first words for Quick redact only when the second reading is Latin.
  const auto words=[](std::initializer_list<const char16_t*> texts){QList<Word> out;for(const auto* t:texts){Word w;w.text=QString::fromUtf16(t);out.append(w);}return out;};
  QVERIFY(mostlyLatin(words({u"--password",u"hunter",u"2"})));QVERIFY(mostlyLatin(words({u"NBA",u"体育"})));
  QVERIFY(!mostlyLatin(words({u"В",u"мире",u"Экономика"})));QVERIFY(!mostlyLatin(words({u"新浪网新闻",u"NBA"})));QVERIFY(!mostlyLatin(words({u"123",u"!"})));
  // ria.ru's menu, read in English (mean 55) then in Russian (mean 88), is
  // replaced; a Latin key or password line that Russian turns into Cyrillic
  // look-alikes rises little (71 to 76) and stays as read (Sol S16-S21 on #1986).
  QVERIFY(!mostlyLatin(words({u"В",u"мире",u"Экономика",u"Общество"})));
  QVERIFY(takeOther({true,55*4,88*4,4,4},false));
  QVERIFY(!mostlyLatin(words({u"ҒАКЕ7ОШЗКТУ5ОР2Х4С"})));
  QVERIFY(!takeOther({true,71,76,1,1},false));
  // A Latin reading needs only to be surer.
  QVERIFY(takeOther(readings[3],true));QVERIFY(!takeOther(readings[1],true));QVERIFY(!takeOther({true,90*4,80*4,4,4},true));QVERIFY(!takeOther({false,10,90,1,1},true));
 }
 // #1981: a composite's pieces map back to their own source pixels, at any
 // scale and polarity, and a box in a gap belongs to no piece.
 void scriptCompositeMapsBack() {
  QByteArray grey(200*100,char(255));
  for(int y=40;y<50;++y)for(int x=60;x<120;++x)grey[y*200+x]=0;
  const GreyView view{reinterpret_cast<const uint8_t*>(grey.constData()),200,100,200};
  QByteArray dark(200*100,char(20));const GreyView night{reinterpret_cast<const uint8_t*>(dark.constData()),200,100,200};
  const QList<PieceSource> pieces{{view,QRect(50,35,80,20),255,false,2.0},{night,QRect(10,10,40,10),20,true,1.0}};
  const auto c=composite(pieces,16);
  QCOMPARE(c.tops,(QList<int>{0,56}));QCOMPARE(c.heights,(QList<int>{40,10}));QCOMPARE(c.image.width,160);QCOMPARE(c.image.height,66);
  // The ink is where the source put it, scaled; the dark piece is inverted to a light one.
  QCOMPARE(uint8_t(c.image.pixels.at(qsizetype(2*(45-35))*160+2*(90-50))),uint8_t(0));
  QVERIFY(uint8_t(c.image.pixels.at(qsizetype(60)*160+5))>200);
  QCOMPARE(pieceAt(c,QRect(20,18,10,4)),0);QCOMPARE(pieceAt(c,QRect(20,44,10,4)),-1);QCOMPARE(pieceAt(c,QRect(2,58,4,4)),1);
  QCOMPARE(pieceToSource(c,0,pieces[0],QRect(20,10,120,20)),QRect(60,40,60,10));
  QCOMPARE(pieceToSource(c,1,pieces[1],QRect(4,58,8,4)),QRect(14,12,8,4));
  // A code's area is the background, as in a band copy (Sol S6 on #1986).
  const Quad code{QPoint(80,38),QPoint(100,38),QPoint(100,52),QPoint(80,52)};
  const QList<PieceSource> masked{{view,QRect(50,35,80,20),255,false,1.0,{code}}};
  QCOMPARE(uint8_t(composite(masked,0).image.pixels.at(qsizetype(45-35)*80+(90-50))),uint8_t(255));
  QCOMPARE(compositePixels(pieces,16),qint64(160)*66);
  QCOMPARE(paddedPiece(QRect(10,10,100,30),QRect(0,0,200,100)),QRect(0,0,120,50));
  QCOMPARE(paddedPiece(QRect(10,10,100,6),QRect(0,0,200,100)),QRect(6,6,108,14));
 }
 // #1981: Chinese, Japanese and Thai words join without spaces; Korean and
 // Latin words keep theirs.
 void unspacedScriptsJoin() {
  Recognition job;job.lines={{QRect(0,0,400,20),0,0,false},{QRect(0,30,400,20),0,0,false}};
  const auto add=[&](const QString& text,int line){Word w;w.text=text;w.line=line;w.rect=QRect(int(job.words.size())*20,line*30,18,18);job.words.append(w);};
  add(QStringLiteral("新浪"),0);add(QStringLiteral("网，"),0);add(QStringLiteral("NBA"),0);add(QStringLiteral("体育"),0);
  add(QStringLiteral("한국"),1);add(QStringLiteral("뉴스"),1);add(QStringLiteral("ข่าว"),1);add(QStringLiteral("วันนี้"),1);
  // Across a real gap, a character's height or more, the space stays.
  job.lines.append({QRect(0,60,400,20),0,0,false});
  {Word w;w.text=QStringLiteral("中文");w.line=2;w.rect=QRect(0,60,18,18);job.words.append(w);w.text=QStringLiteral("汉字");w.rect=QRect(60,60,18,18);job.words.append(w);}
  // Fullwidth Latin is spaced like Latin (Sol S7 on #1986).
  job.lines.append({QRect(0,90,400,20),0,0,false});
  {Word w;w.text=QStringLiteral("ＡＢＣ");w.line=3;w.rect=QRect(0,90,18,18);job.words.append(w);w.text=QStringLiteral("ＤＥＦ");w.rect=QRect(20,90,18,18);job.words.append(w);}
  joinUnspaced(job);
  QCOMPARE(copiedText(job),QStringLiteral("新浪网， NBA 体育\n한국 뉴스 ข่าววันนี้\n中文 汉字\nＡＢＣ ＤＥＦ"));
 }
 // A code's area is filled with the background in every band copy, so no word
 // can come from its modules. Here the "code" is a checkerboard on white.
 void codeAreasAreBlank(){
  const int width=300,height=200;QByteArray grey(width*height,char(255));
  for(int y=50;y<150;++y)for(int x=100;x<200;++x)grey[y*width+x]=char((x+y)%2?0:255);
  const GreyView view{reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width};
  const QList<Quad> codes{Quad{QPoint(100,50),QPoint(199,50),QPoint(199,149),QPoint(100,149)}};
  for(const double scale:{1.0,2.0}){
   const auto band=bandImage(view,{0,height,false},scale,4,codes,255,false);
   for(const char p:band.pixels)QCOMPARE(uchar(p),uchar(255));
  }
 }
 // #1894: a line of faint ink alone (comment grey beside brighter text on a dark page), which
 // Otsu's threshold turns to background, is found as a band to read again; brighter lines and a
 // smooth gradient are not. Stretched, its darkest pixel is black and the background white.
 void faintLinesAreFoundForASecondRead(){
  const int width=400,height=160;
  const auto page=[&](int faintInk,bool gradient){
   QByteArray grey(width*height,char(35));
   for(int y=0;y<height;++y)for(int x=0;x<width;++x){
    if(gradient)grey[y*width+x]=char(35+x*40/width);
    const bool glyph=(x/2)%2==0&&x>=20&&x<380;
    if(glyph&&((y>=10&&y<22)||(y>=40&&y<52)||(y>=70&&y<82)))grey[y*width+x]=char(220);
    if(glyph&&faintInk&&y>=100&&y<112)grey[y*width+x]=char(faintInk);
   }
   return grey;
  };
  const auto lines=[&](const QByteArray& grey){
   const GreyView view{reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width};
   return faintLines(measure(view,{}),width,height);
  };
  const auto found=lines(page(72,false));
  QCOMPARE(found.size(),qsizetype(1));
  QVERIFY(found.first().top<=100&&found.first().bottom>=112&&found.first().bottom-found.first().top<=20);
  QVERIFY(lines(page(0,false)).isEmpty());
  // A bright line two rows above stays out of the faint band (Sol on #1904): its ink would pull
  // the band's threshold above the faint line again.
  {auto tight=page(72,false);
   for(int y=86;y<97;++y)for(int x=20;x<380;++x)if((x/2)%2==0)tight[y*width+x]=char(220);
   // and two bright pixels in each of the rows just above it, which a padding of two would take in.
   for(const int y:{97,98})for(const int x:{30,31})tight[y*width+x]=char(220);
   const auto close=lines(tight);
   QCOMPARE(close.size(),qsizetype(1));QVERIFY2(close.first().top>=99,qPrintable(QString::number(close.first().top)));}
  QVERIFY(lines(page(0,true)).isEmpty());
  GreyImage band;band.width=4;band.height=1;band.pixels=QByteArray("\xb6\xc8\xdc\xdc",4);
  stretchContrast(band,220);
  QCOMPARE(uchar(band.pixels.at(0)),uchar(0));QCOMPARE(uchar(band.pixels.at(3)),uchar(255));
  QVERIFY(uchar(band.pixels.at(1))>0&&uchar(band.pixels.at(1))<255);
 }
 // #1912: a trimmed panel grows through its window's plain background to a
 // faint line below and beside its text, and stops at the window's edge on a
 // desktop of another shade; then that line is found as faint.
 void panelsGrowThroughTheirWindow(){
  const int width=900,height=500;
  QByteArray grey(width*height,char(21));                       // desktop
  for(int y=40;y<400;++y)for(int x=60;x<760;++x)grey[y*width+x]=char(44);   // window
  for(int line=0;line<5;++line)for(int y=80+line*30;y<92+line*30;++y)for(int x=100;x<300;++x)if((x/3)%2==0)grey[y*width+x]=char(190);
  for(int y=260;y<272;++y)for(int x=100;x<700;++x)if((x/3)%2==0)grey[y*width+x]=char(70);   // faint, longer
  const GreyView view{reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width};
  const QRect trimmed(92,72,216,160);
  const auto grown=plainAround(view,trimmed,{},44);
  QCOMPARE(grown,QRect(QPoint(60,40),QPoint(759,399)));
  const GreyView window{view.row(grown.y())+grown.x(),grown.width(),grown.height(),width};
  const auto found=faintLines(measure(window,{}),grown.width(),grown.height());
  QCOMPARE(found.size(),qsizetype(1));QVERIFY(found.first().top<=260-40&&found.first().bottom>=272-40);
  // A long faint line below the read rows that Otsu takes for ink over the
  // whole window is still read again as text the first pass never saw.
  {auto heavy=grey;
   for(int y=320;y<338;++y)for(int x=80;x<740;++x)if(x%3!=0)heavy[y*width+x]=char(70);
   const GreyView heavyView{reinterpret_cast<const uint8_t*>(heavy.constData()),width,height,width};
   const auto g=plainAround(heavyView,trimmed,{},44);
   const GreyView w{heavyView.row(g.y())+g.x(),g.width(),g.height(),width};
   const auto prof=measure(w,{});
   const int readTop=trimmed.top()-g.top(),readBottom=trimmed.bottom()+1-g.top();
   const auto unread=unreadLines(prof,g.width(),g.height(),readTop,readBottom);
   // The faint line at row 260 and the heavy one, both below the read rows.
   QCOMPARE(unread.size(),qsizetype(2));
   QVERIFY(unread.first().top>=readBottom&&unread.first().top<=260-g.top());
   QVERIFY(unread.last().top<=320-g.top()&&unread.last().bottom>=338-g.top());}
  // Never into another panel: one beside it on the same plain background.
  QCOMPARE(plainAround(view,trimmed,{QRect(500,40,100,360)},44).right(),499);
  // A dense faint line, two thirds ink across the window, still lets it grow past (Sol on #1920).
  {auto dense=grey;
   for(int y=300;y<312;++y)for(int x=60;x<760;++x)if(x%3!=0)dense[y*width+x]=char(70);
   const GreyView denseView{reinterpret_cast<const uint8_t*>(dense.constData()),width,height,width};
   QCOMPARE(plainAround(denseView,trimmed,{},44),QRect(QPoint(60,40),QPoint(759,399)));}
  // A stripe of the window's shade across the desktop below does not carry it out.
  {auto striped=grey;
   for(int y=400;y<height;++y)for(int x=60;x<300;++x)striped[y*width+x]=char(44);
   const GreyView stripedView{reinterpret_cast<const uint8_t*>(striped.constData()),width,height,width};
   QCOMPARE(plainAround(stripedView,trimmed,{},44).bottom(),399);}
 }
 // #1911: only an uncertain word shaped like a key or token is read again;
 // its line's rows, joined with a neighbour's, and the least confident first
 // when there are too many. The copy read again is dark ink on white whatever
 // the page's polarity or contrast.
 void uncertainTokensAreReadAgain(){
  QVERIFY(uncertainToken(QStringLiteral("ghp_a1B2c3D4e5F6g7"),40));
  QVERIFY(uncertainToken(QStringLiteral("\"sk-ant-api03-x9Y8z7\","),69));
  QVERIFY(!uncertainToken(QStringLiteral("ghp_a1B2c3D4e5F6g7"),70));       // confident
  QVERIFY(!uncertainToken(QStringLiteral("internationalization"),20));    // no digit
  QVERIFY(!uncertainToken(QStringLiteral("2026-11-22.193401"),20));       // no letter
  QVERIFY(!uncertainToken(QStringLiteral("\"a1b2c3d4e5f\""),20));        // 11 once trimmed
  // Words of one row are one band, the least confident band first; a dense
  // run of rows is cut into bands of at most four word heights.
  const auto bands=tokenLines({{QRect(10,100,200,12),50},{QRect(300,104,100,12),20},{QRect(10,10,200,12),60}},200);
  QCOMPARE(bands.size(),qsizetype(2));
  QCOMPARE(bands[0].band.top,100-5);QCOMPARE(bands[0].band.bottom,116+5);QCOMPARE(bands[0].confidence,20.f);
  QCOMPARE(bands[1].band.top,10-5);QCOMPARE(bands[1].band.bottom,22+5);QCOMPARE(bands[1].confidence,60.f);
  QList<TokenWord> dense;for(int y=0;y<240;y+=16)dense.append({QRect(10,y,300,12),50});
  const auto cut=tokenLines(dense,400);
  QVERIFY(cut.size()>=4);
  for(const auto& b:cut)QVERIFY2(b.band.bottom-b.band.top<=48,qPrintable(QString::number(b.band.bottom-b.band.top)));
  const int width=320,height=80;
  for(const auto& [paper,ink]:{std::pair{30,200},std::pair{240,40},std::pair{30,62},std::pair{0x58,0x93}}){
   QByteArray grey(width*height,char(paper));
   for(int y=30;y<42;++y)for(int x=20;x<300;++x)if((x/3)%2==0)grey[y*width+x]=char(ink);
   const auto copy=contrastBand({reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width},{26,46,false},2,4,{});
   QCOMPARE(copy.width,width*2+8);QCOMPARE(copy.height,20*2+8);
   int darkest=255,lightest=0;
   for(int y=0;y<copy.height;++y)for(int x=0;x<copy.width;++x){const int v=uchar(copy.pixels.at(y*copy.width+x));darkest=std::min(darkest,v);lightest=std::max(lightest,v);}
   QVERIFY2(darkest<=40,qPrintable(QStringLiteral("paper %1 ink %2: darkest %3").arg(paper).arg(ink).arg(darkest)));
   QCOMPARE(lightest,255);
   // The rows above the glyphs are paper: white.
   QCOMPARE(uchar(copy.pixels.at((4+2)*copy.width+copy.width/2)),uchar(255));
  }
 }
 // Every row is in a band; bands cut at a gap meet, bands cut with no gap
 // overlap by two lines; a word cut by a seam comes from the band that holds
 // it whole, and a word seen in both bands is kept once.
 void seamsLoseAndDoubleNoLine(){
  for(const int gap:{4,0}){
   const int width=4000,height=4000;PlanLimits limits;limits.forcedScale=1;
   const auto p=plan(width,height,lines(width,height,12,gap),limits);
   QVERIFY(p.banded());QCOMPARE(p.bands.first().top,0);QCOMPARE(p.bands.last().bottom,height);
   for(int i=1;i<p.bands.size();++i){
    QVERIFY(p.bands[i].top>p.bands[i-1].top);
    QCOMPARE(p.bands[i-1].bottom-p.bands[i].top,gap?0:24);
    QCOMPARE(p.bands[i].seamAbove,gap==0);
   }
  }
  const Band first{0,200,false},second{176,400,true};
  // The second band lists the seam line's words in the engine's logical
  // order: left to right, or right to left as for Arabic or Hebrew.
  const auto merged=[&](bool rightToLeft){
   Recognition job;
   BandText a;a.lines={{QRect(0,100,1000,20),0},{QRect(0,185,1000,15),0},{QRect(0,178,1000,18),0}};
   a.words={{"kept",QRect(10,100,40,18),90,0},{"partial",QRect(10,185,40,15),40,1},{"twice",QRect(300,178,40,18),70,2}};
   // In the second band, row 4 is source row 180: the line the first band cut through.
   BandText b;b.lines={{QRect(0,2,1000,20),0},{QRect(0,40,1000,20),0}};
   const BandText::Item twice{"twice",QRect(300,2,40,18),95,0},whole{"whole",QRect(10,4,40,18),88,0};
   b.words=rightToLeft?QList<BandText::Item>{twice,whole}:QList<BandText::Item>{whole,twice};
   b.words.append({"next",QRect(10,40,40,18),91,1});
   const int firstWord=mergeBand(job,a,first,nullptr,0,1,0,0,1000,400);
   mergeBand(job,b,second,&first,firstWord,1,0,1,1000,400);
   return copiedText(job);
  };
  // The line the seam crossed is one line, in the engine's order, and the
  // band boundary is not a paragraph break.
  QCOMPARE(merged(false),QStringLiteral("kept\nwhole twice\nnext"));
  QCOMPARE(merged(true),QStringLiteral("kept\ntwice whole\nnext"));
 }
 // Parallel recognition: a single pass is cut into strips at blank row gaps,
 // each recognized on its own and merged by its index, whatever order the
 // strips finished in. Every line comes out once, in page order, and a strip
 // boundary is not a paragraph break.
 // A dense block whose rows are all inked (a border down its side, and
 // descenders and ascenders meeting between lines) is cut between lines too.
 void stripsKeepEveryLineOnceInOrder_data(){
  QTest::addColumn<bool>("blankGaps");
  QTest::newRow("blank-gaps")<<true;
  QTest::newRow("no-blank-row")<<false;
 }
 void stripsKeepEveryLineOnceInOrder(){
  QFETCH(bool,blankGaps);
  const int width=1000,height=600;auto profile=lines(width,height,12,8);
  if(!blankGaps){
   profile.lineHeight=0;  // no blank row, so no line height either
   for(int y=0;y<height;++y){const int r=y%20;profile.rowInk[y]=r<12?width/4:r==12||r==19?40:8;}
   for(int y=0;y<height;++y)QVERIFY(!profile.blank(y,width));
  }
  const auto cut=strips(profile,width,height,4);
  QVERIFY(cut.size()>1);QCOMPARE(cut.first().top,0);QCOMPARE(cut.last().bottom,height);
  for(int i=0;i<cut.size();++i){
   QVERIFY(!cut[i].seamAbove);if(i)QCOMPARE(cut[i].top,cut[i-1].bottom);
   if(i)QVERIFY2(cut[i].top%20>=12,qPrintable(QString::number(cut[i].top)));  // never through a line
  }
  // One word per text line, in each strip's own pixels.
  QList<BandText> parts(cut.size());QStringList expected;
  for(int y=0,n=0;y<height;y+=20,++n){
   int s=0;while(s+1<cut.size()&&y>=cut[s].bottom)++s;
   const int local=y-cut[s].top;
   parts[s].lines.append({QRect(0,local,width,12),0});
   parts[s].words.append({QStringLiteral("w%1").arg(n),QRect(10,local,40,12),90,int(parts[s].lines.size()-1)});
   expected.append(QStringLiteral("w%1").arg(n));
  }
  Recognition job;int first=0;
  for(int i=0;i<cut.size();++i)first=mergeBand(job,parts[i],cut[i],i?&cut[i-1]:nullptr,first,1,0,i,width,height);
  QCOMPARE(copiedText(job),expected.join(QLatin1Char('\n')));
  QCOMPARE(job.lines.size(),qsizetype(expected.size()));
 }
 // Whole screens: two windows side by side are two panels, read left then
 // right, each holding every one of its lines once; a single column of the
 // same text is one panel, the whole image, read as before, also when one of
 // its lines runs far past the others.
 void panelsSplitWindowsNotColumnsOfText(){
  const int width=1200,height=400;
  // Fake glyphs: 6 px wide marks with 3 px gaps, 12 px lines, 8 px apart.
  const auto page=[&](const QList<QRect>& columns){
   QByteArray grey(width*height,char(255));
   for(const auto& c:columns)for(int y=c.top();y+12<=c.bottom();y+=20)for(int x=c.left();x+6<=c.right();x+=9)
    for(int dy=0;dy<12;++dy)for(int dx=0;dx<6;++dx)grey[(y+dy)*width+x+dx]=char(20);
   return grey;
  };
  const QRect left(20,20,500,360),right(680,20,500,360);
  const auto two=page({left,right});
  const auto found=panels({reinterpret_cast<const uint8_t*>(two.constData()),width,height,width},{},12);
  QCOMPARE(found.size(),2);
  QVERIFY(found[0].contains(left.adjusted(0,0,-6,-6)));QVERIFY(found[1].contains(right.adjusted(0,0,-6,-6)));
  QVERIFY(found[0].right()<found[1].left());
  const auto one=page({QRect(20,20,1160,360)});
  QCOMPARE(panels({reinterpret_cast<const uint8_t*>(one.constData()),width,height,width},{},12),QList<QRect>{QRect(0,0,width,height)});
  // On a tall page, one long line (a token) past the others of its column
  // is not cut off into panels of its own.
  const int tallWidth=2400,tall=1500;
  QByteArray tallPage(tallWidth*tall,char(255));
  for(int y=20;y+12<=tall-20;y+=20){
   for(int x=20;x+6<=620;x+=9)for(int dy=0;dy<12;++dy)for(int dx=0;dx<6;++dx)tallPage[(y+dy)*tallWidth+x+dx]=char(20);
   // The long line's tail: dense thin strokes, too little activity a column
   // for the noise floor of a tall page, and two groups of tall glyphs
   // (brackets) that stand above it, as a token's tail had.
   if(y==700){
    for(int x=620;x<2300;x+=4)for(int dy=2;dy<10;++dy)tallPage[(y+dy)*tallWidth+x]=char(20);
    for(const int group:{1500,2200})for(int x=group;x<group+12;x+=4)for(int dy=-10;dy<20;++dy)tallPage[(y+dy)*tallWidth+x]=char(20);
   }
  }
  QCOMPARE(panels({reinterpret_cast<const uint8_t*>(tallPage.constData()),tallWidth,tall,tallWidth},{},12),QList<QRect>{QRect(0,0,tallWidth,tall)});
 }
 // An emoji takes the place of what Tesseract read for it, a stray letter
 // glued to a word or a symbol of its own, and joins a neighbour without a
 // space when its glyph touches it: "I ❤️ this" and "Hello👋", whatever the
 // background.
 void emojiReplaceWhatTesseractMadeOfThem(){
  const auto& t=EmojiTemplates::builtIn();QVERIFY(t.count()>6000);
  const int heart=find(t,QString::fromUtf8("\u2764\ufe0f")),wave=find(t,QString::fromUtf8("\U0001F44B"),1);
  QVERIFY(heart>=0&&wave>=0);
  // White, a dark theme, and a saturated chat bubble the emoji sit inside.
  for(const Rgb background:{Rgb{255,255,255},Rgb{49,51,56},Rgb{20,90,165}}){
   Canvas canvas(220,40,background);
   canvas.draw(t,heart,QRect(40,10,22,20));canvas.draw(t,wave,QRect(147,10,20,21));
   Recognition job;job.lines={{QRect(0,8,220,24),0,0}};
   // "IW this Hellow": the W is the heart, the last w the wave, glued to "Hello".
   job.words={word("IW",{QRect(20,12,6,16),QRect(40,10,22,20)},43,1),word("this",{QRect(70,12,6,16),QRect(77,12,6,16),QRect(84,12,6,16),QRect(91,12,6,16)},96),
              word("Hellow",{QRect(110,12,6,16),QRect(117,12,6,16),QRect(124,12,6,16),QRect(131,12,6,16),QRect(138,12,8,16),QRect(147,10,20,21)},88,5)};
   QCOMPARE(recognized(job,canvas.view()),QString::fromUtf8("I \u2764\ufe0f this Hello\U0001F44B"));
  }
 }
 // A plain shape such as a red dot is matched, so it is not taken for a stop
 // sign, but never named; a glyph that only roughly fits a template that stands
 // out little from the background (a faint letter against a dark disc) is not
 // named; and emoji on no line of text get a line of their own, a tall narrow
 // one included.
 void emojiNeverNameShapesOrFaintFits(){
  const auto& t=EmojiTemplates::builtIn();
  const int face=find(t,QString::fromUtf8("\U0001F602")),dot=find(t,QString::fromUtf8("\U0001F534")),moon=find(t,QString::fromUtf8("\U0001F311")),merperson=find(t,QString::fromUtf8("\U0001F9DC"));
  QVERIFY(face>=0&&dot>=0&&moon>=0&&merperson>=0&&t.shape(dot)&&!t.shape(face));
  Canvas canvas(200,100,Rgb{30,30,30});
  canvas.draw(t,dot,QRect(100,10,20,20));canvas.draw(t,face,QRect(60,50,20,20));
  canvas.draw(t,merperson,QRect(90,45,int(std::lround(40*t.aspect(merperson))),40));
  // A dim blue letter-sized blob where a dark disc would fit loosely.
  for(int y=12;y<26;++y)for(int x=20;x<32;++x)if((x-26)*(x-26)+(y-19)*(y-19)<=30){char* o=canvas.rgb.data()+3*(y*200+x);o[0]=char(40);o[1]=char(60);o[2]=char(110);}
  Recognition job;job.lines={{QRect(0,8,200,24),0,0}};
  job.words={word("o",{QRect(20,12,12,14)},95),word("@",{QRect(100,10,20,20)},60),word("end",{QRect(130,12,6,16),QRect(137,12,6,16),QRect(144,12,6,16)},96)};
  QCOMPARE(recognized(job,canvas.view()),QString::fromUtf8("o @ end\n\U0001F602 \U0001F9DC"));
 }
 // Covers the batched coarse shortlist (>= 8 candidates on one background),
 // direct-streaming single-background fast path, DirectPatch (scale == 1) and
 // IntegralPatch (scale < 1) scoring, glyphs touching all four image edges,
 // glued pairs, explicit hit identities/styles/rectangles, and keepCandidates
 // parity without false positives on syntax-like colour bars.
 void emojiScanFastPathsAndEdgeCases(){
  const auto& t=EmojiTemplates::builtIn();
  const QStringList glyphs={
   QString::fromUtf8("\U0001F602"),QString::fromUtf8("\u2764\ufe0f"),
   QString::fromUtf8("\U0001F525"),QString::fromUtf8("\U0001F680"),
   QString::fromUtf8("\U0001F389"),QString::fromUtf8("\U0001F44D"),
   QString::fromUtf8("\U0001F308"),QString::fromUtf8("\U0001F355"),
  };
  QList<int> idx;
  for(const auto& g:glyphs){const int i=find(t,g);QVERIFY(i>=0);idx.append(i);}
  struct Placed { QString text;int style;QRect rect; };
  QList<Placed> expected;
  const auto place=[&](Canvas& canvas,int ti,const QRect& r){
   canvas.draw(t,ti,r);
   expected.append({t.text(ti),t.style(ti),r});
  };
  constexpr int W=420,H=220;
  Canvas canvas(W,H,Rgb{30,32,38});
  // Row 1: 8 native-scale (<= 20px) emoji on one dark background (exercises batched shortlist + DirectPatch),
  // touching the top-left (0,0) and top-right (W-w,0) borders.
  for(int i=0;i<8;++i){
   const int w=std::min(20,std::max(10,int(std::lround(20*t.aspect(idx[i])))));
   const int x=(i==0)?0:(i==7)?(W-w):(2+i*50);
   place(canvas,idx[i],QRect(x,0,w,20));
  }
  // Row 2: large scale < 1 emoji (40px and 60px, exercises IntegralPatch 2-row streaming SAT)
  // plus a glued touching pair (exercises wide-box left/right sub-shortlists and pending split).
  place(canvas,idx[0],QRect(12,48,int(std::lround(40*t.aspect(idx[0]))),40));
  place(canvas,idx[2],QRect(76,44,int(std::lround(60*t.aspect(idx[2]))),60));
  const int gw0=int(std::lround(20*t.aspect(idx[1]))),gw1=int(std::lround(20*t.aspect(idx[3])));
  place(canvas,idx[1],QRect(170,56,gw0,20));
  place(canvas,idx[3],QRect(170+gw0+1,56,gw1,20));
  // Bottom-left (0, H-20) and bottom-right (W-w, H-20) border-touching glyphs.
  const int bw0=std::min(20,std::max(10,int(std::lround(20*t.aspect(idx[5])))));
  const int bw1=std::min(20,std::max(10,int(std::lround(20*t.aspect(idx[6])))));
  place(canvas,idx[5],QRect(0,H-20,bw0,20));
  place(canvas,idx[6],QRect(W-bw1,H-20,bw1,20));
  // Distinct-background single-candidate panel (exercises direct-streaming groupSize <= 2 path).
  for(int y=120;y<188;++y)for(int x=28;x<116;++x){
   char* p=canvas.rgb.data()+3*(y*W+x);p[0]=char(244);p[1]=char(240);p[2]=char(228);
  }
  place(canvas,idx[4],QRect(52,140,int(std::lround(20*t.aspect(idx[4]))),20));
  // Synthetic colourful syntax-highlighted code bars that must never produce emoji hits.
  for(int b=0;b<6;++b){
   const Rgb col=(b%3==0)?Rgb{220,75,75}:(b%3==1)?Rgb{80,195,120}:Rgb{95,155,235};
   for(int y=135;y<147;++y)for(int x=140+b*40;x<162+b*40;++x){
    if((x+y)%3==0)continue;
    char* p=canvas.rgb.data()+3*(y*W+x);p[0]=char(col.r);p[1]=char(col.g);p[2]=char(col.b);
   }
  }
  const auto normal=findEmoji(canvas.view(),t);
  QVERIFY(!normal.cut);
  QCOMPARE(normal.hits.size(),expected.size());
  // Verify every placed glyph matches an explicit hit by identity, style, and rectangle.
  QList<bool> matched(normal.hits.size(),false);
  for(const auto& exp:expected){
   int foundIdx=-1;
   for(qsizetype hi=0;hi<normal.hits.size();++hi){
    if(matched[hi])continue;
    const auto& h=normal.hits[hi];
    if(h.text==exp.text&&h.style==exp.style&&h.rect.intersects(exp.rect)&&
       std::abs(h.rect.center().x()-exp.rect.center().x())<=2&&
       std::abs(h.rect.center().y()-exp.rect.center().y())<=2){
     foundIdx=int(hi);break;
    }
   }
   QVERIFY2(foundIdx>=0,qPrintable(QString("Missing expected emoji %1 at (%2,%3,%4x%5)")
    .arg(exp.text).arg(exp.rect.x()).arg(exp.rect.y()).arg(exp.rect.width()).arg(exp.rect.height())));
   matched[foundIdx]=true;
  }
  // Verify keepCandidates=true finds the exact same hits and populates examined diagnostics.
  EmojiOptions diag;diag.keepCandidates=true;
  const auto withDiag=findEmoji(canvas.view(),t,diag);
  QVERIFY(!withDiag.cut);
  QCOMPARE(withDiag.hits.size(),normal.hits.size());
  QCOMPARE(withDiag.examined.size(),qsizetype(withDiag.candidates));
  QVERIFY(withDiag.examined.size()>=14);
  for(qsizetype i=0;i<normal.hits.size();++i){
   QCOMPARE(withDiag.hits[i].text,normal.hits[i].text);
   QCOMPARE(withDiag.hits[i].style,normal.hits[i].style);
   QCOMPARE(withDiag.hits[i].rect,normal.hits[i].rect);
   QVERIFY(std::abs(withDiag.hits[i].distance-normal.hits[i].distance)<1e-6);
  }
 }
 // Verifies that the built-in template pack satisfies the premultiplication and
 // 2x2 coarse-vs-full consistency invariants relied on by coarse pruning.
 void emojiBuiltInCoarseToFullBound(){
  const auto& t=EmojiTemplates::builtIn();
  QVERIFY(t.count()>0);
  QCOMPARE(t.side(),2*t.coarseSide());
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
      QVERIFY(cf+cinva<=255);
      const int fgErr=std::abs(4*cf-(int(fp[q0+c])+int(fp[q1+c])+int(fp[q2+c])+int(fp[q3+c])));
      err+=fgErr+aErr+rErr;
     }
    }
   }
   if(err>maxTmplErr)maxTmplErr=err;
  }
  QVERIFY(t.coarseToFullSlack()>0);
  QVERIFY(maxTmplErr+4*3*cs*cs<=t.coarseToFullSlack());
 }
 // Regression for mid-batch cancellation during pending-box matching when
 // additional candidates remain in the same batch: builds a genuinely connected
 // wide pair (4 candidates producing 5 hits) and exercises every stop() call
 // index deterministically, verifying pending-loop cancellation without OOB access.
 void emojiCancellationMidBatchPending(){
  const auto& t=EmojiTemplates::builtIn();
  const int a=find(t,QString::fromUtf8("\U0001F602"));
  const int b=find(t,QString::fromUtf8("\U0001F525"));
  const int c=find(t,QString::fromUtf8("\U0001F680"));
  const int d=find(t,QString::fromUtf8("\U0001F355"));
  QVERIFY(a>=0&&b>=0&&c>=0&&d>=0);
  Canvas canvas(240,80,Rgb{28,30,36});
  // Candidate 0 is a genuinely connected glued pair (bridged across its 2px seam
  // so scanSeeds/group emits one wide candidate that splits via pending);
  // candidates 1..3 share the same background and batch.
  const int wa=int(std::lround(20*t.aspect(a))),wb=int(std::lround(20*t.aspect(b)));
  canvas.draw(t,a,QRect(10,24,wa,20));
  canvas.draw(t,b,QRect(10+wa,24,wb,20));
  for(int y=32;y<36;++y)for(int x=10+wa-2;x<10+wa+2;++x){
   char* o=canvas.rgb.data()+3*(y*240+x);o[0]=char(245);o[1]=char(190);o[2]=char(40);
  }
  canvas.draw(t,c,QRect(90,24,int(std::lround(20*t.aspect(c))),20));
  canvas.draw(t,d,QRect(140,24,int(std::lround(20*t.aspect(d))),20));
  canvas.draw(t,a,QRect(190,24,wa,20));

  int totalCalls=0;
  const auto full=findEmoji(canvas.view(),t,{},[&]{++totalCalls;return false;});
  QVERIFY(!full.cut);
  QCOMPARE(full.candidates,4);
  QCOMPARE(full.hits.size(),qsizetype(5));
  QVERIFY(totalCalls>=6);

  bool sawMidBatchPendingStop=false;
  for(int stopAt=1;stopAt<=totalCalls;++stopAt){
   int calls=0;
   bool fullDoneReleased=false;
   ColourView view=canvas.view();
   view.done=[&](int from,int to){if(from==0&&to==canvas.height)fullDoneReleased=true;};
   const auto cut=findEmoji(view,t,{},[&]{return ++calls>=stopAt;});
   QVERIFY(cut.cut);
   QVERIFY(fullDoneReleased);
   QVERIFY(cut.hits.size()<=full.hits.size());
   if(cut.candidates==1&&cut.hits.size()==1)sawMidBatchPendingStop=true;
  }
  QVERIFY(sawMidBatchPendingStop);
 }
 // Regression tests for custom EmojiTemplates::load() packs:
 // 1) coarse/full plane mismatch (blue coarse, red full) must still match in
 //    both normal and diagnostic modes,
 // 2) nonstandard template dimensions (64x64 full, 16x16 coarse, count=1),
 // 3) exact std::lround compositing boundary (bg=11, invA=197, fg=31),
 // 4) equal-score tie-breaking for identical templates, plain-shape suppression,
 //    and symmetric shape rectangles.
 void emojiCustomTemplatesAndBounds(){
  // 1) Coarse/full mismatch counterexample: opaque blue 10x10 coarse, opaque red 20x20 full.
  {
   CustomTemplateSpec spec;
   spec.text=QByteArrayLiteral("RED");
   spec.coarse.resize(10*10*4);
   for(int i=0;i<100;++i){spec.coarse[4*i]=0;spec.coarse[4*i+1]=0;spec.coarse[4*i+2]=255;spec.coarse[4*i+3]=255;}
   spec.full.resize(20*20*4);
   for(int i=0;i<400;++i){spec.full[4*i]=255;spec.full[4*i+1]=0;spec.full[4*i+2]=0;spec.full[4*i+3]=255;}
   const QByteArray blob=buildCustomTemplates(20,10,{spec});
   EmojiTemplates custom;
   QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
   QCOMPARE(custom.coarseToFullSlack(),-1);
   Canvas canvas(80,80,Rgb{255,255,255});
   canvas.draw(custom,0,QRect(30,30,20,20));
   const auto normal=findEmoji(canvas.view(),custom);
   EmojiOptions diag;diag.keepCandidates=true;
   const auto withDiag=findEmoji(canvas.view(),custom,diag);
   QCOMPARE(normal.hits.size(),qsizetype(1));
   QCOMPARE(normal.hits[0].text,QStringLiteral("RED"));
   QCOMPARE(withDiag.hits.size(),qsizetype(1));
   QCOMPARE(withDiag.hits[0].text,normal.hits[0].text);
   QCOMPARE(withDiag.hits[0].rect,normal.hits[0].rect);
  }
  // 2) Nonstandard dimensions: side=64, coarseSide=16, count=1 (ink touches all 4 edges).
  {
   CustomTemplateSpec spec;
   spec.text=QByteArrayLiteral("BIG64");
   spec.coarse.assign(16*16*4,0);
   spec.full.assign(64*64*4,0);
   for(int y=0;y<16;++y)for(int x=0;x<16;++x){
    const int i=(y*16+x)*4;
    const bool inner=(x>=4&&x<12&&y>=4&&y<12);
    spec.coarse[i]=inner?40:240;spec.coarse[i+1]=inner?160:180;spec.coarse[i+2]=inner?230:20;spec.coarse[i+3]=255;
   }
   for(int y=0;y<64;++y)for(int x=0;x<64;++x){
    const int i=(y*64+x)*4;
    const bool inner=(x>=16&&x<48&&y>=16&&y<48);
    spec.full[i]=inner?40:240;spec.full[i+1]=inner?160:180;spec.full[i+2]=inner?230:20;spec.full[i+3]=255;
   }
   const QByteArray blob=buildCustomTemplates(64,16,{spec});
   EmojiTemplates custom;
   QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
   Canvas canvas(120,120,Rgb{20,24,30});
   canvas.draw(custom,0,QRect(28,28,64,64));
   const auto normal=findEmoji(canvas.view(),custom);
   EmojiOptions diag;diag.keepCandidates=true;
   const auto withDiag=findEmoji(canvas.view(),custom,diag);
   QCOMPARE(normal.hits.size(),qsizetype(1));
   QCOMPARE(normal.hits[0].text,QStringLiteral("BIG64"));
   QCOMPARE(withDiag.hits.size(),qsizetype(1));
   QCOMPARE(withDiag.hits[0].rect,normal.hits[0].rect);
  }
  // 3) Exact std::lround boundary: bg=11, alpha=58 (invA=197), fg=31 ->
  //    exact 31 + lround(197*11/255.0) = 39 (|39-11|=28, NOT ink), whereas
  //    Q15 gives 40 (|40-11|=29, grey ink) which drops colour share from 1.0 to 0.28.
  {
   CustomTemplateSpec spec;
   spec.text=QByteArrayLiteral("EXACT");
   spec.coarse.resize(10*10*4);
   for(int y=0;y<10;++y)for(int x=0;x<10;++x){
    const int i=y*10+x;
    const bool red=(y==0||y==9||x==4);
    spec.coarse[4*i]=red?255:31;spec.coarse[4*i+1]=red?0:31;spec.coarse[4*i+2]=red?0:31;spec.coarse[4*i+3]=red?255:58;
   }
   spec.full.resize(20*20*4);
   for(int y=0;y<20;++y)for(int x=0;x<20;++x){
    const int i=y*20+x;
    const bool red=(y<2||y>=18||x==8||x==9);
    spec.full[4*i]=red?255:31;spec.full[4*i+1]=red?0:31;spec.full[4*i+2]=red?0:31;spec.full[4*i+3]=red?255:58;
   }
   const QByteArray blob=buildCustomTemplates(20,10,{spec});
   EmojiTemplates custom;
   QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
   Canvas canvas(80,80,Rgb{11,11,11});
   canvas.draw(custom,0,QRect(30,30,20,20));
   const auto scan=findEmoji(canvas.view(),custom);
   QCOMPARE(scan.hits.size(),qsizetype(1));
   QCOMPARE(scan.hits[0].text,QStringLiteral("EXACT"));
  }
  // 4) Equal-score tie-breaking: identical templates, plain-shape suppression,
  //    and symmetric shape rectangles.
  {
   CustomTemplateSpec a;
   a.text=QByteArrayLiteral("FIRST");a.style=1;
   a.coarse.resize(10*10*4);a.full.resize(20*20*4);
   for(int i=0;i<100;++i){a.coarse[4*i]=20;a.coarse[4*i+1]=200;a.coarse[4*i+2]=80;a.coarse[4*i+3]=255;}
   for(int i=0;i<400;++i){a.full[4*i]=20;a.full[4*i+1]=200;a.full[4*i+2]=80;a.full[4*i+3]=255;}
   CustomTemplateSpec b=a;
   b.text=QByteArrayLiteral("SECOND");b.style=2;

   // Two identical emoji: preserves baseline tie-breaking (shortlist=1 selects
   // descending coarse-pop winner SECOND; shortlist=10 keeps both and native fits
   // selects smallest index FIRST), identical in normal and diagnostic modes.
   {
    const QByteArray blob=buildCustomTemplates(20,10,{a,b});
    EmojiTemplates custom;
    QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
    Canvas canvas(80,80,Rgb{255,255,255});
    canvas.draw(custom,0,QRect(30,30,20,20));
    for(const int sl:{1,10}){
     EmojiOptions opt;opt.shortlist=sl;
     const auto normal=findEmoji(canvas.view(),custom,opt);
     opt.keepCandidates=true;
     const auto withDiag=findEmoji(canvas.view(),custom,opt);
     QCOMPARE(normal.hits.size(),qsizetype(1));
     QCOMPARE(normal.hits[0].text,sl==1?QStringLiteral("SECOND"):QStringLiteral("FIRST"));
     QCOMPARE(normal.hits[0].style,sl==1?2:1);
     QCOMPARE(withDiag.hits.size(),qsizetype(1));
     QCOMPARE(withDiag.hits[0].text,normal.hits[0].text);
     QCOMPARE(withDiag.hits[0].rect,normal.hits[0].rect);
    }
   }
   // 5) Colour-share boundary: template with 65/100 coloured ink pixels
   //    (float 0.649999976f) against a 1.0 query and default colourShare=0.35
   //    must be excluded (|double(0.65f) - 1.0| > 0.35), while 66/100 is included,
   //    on both 1-candidate (direct streaming) and 3-candidate (cached laid_) groups.
   {
    const auto makeSharePack=[](int colouredCoarse){
     CustomTemplateSpec spec;
     spec.text=QByteArrayLiteral("EDGE");
     spec.coarse.resize(10*10*4);
     spec.full.resize(20*20*4);
     for(int y=0;y<10;++y)for(int x=0;x<10;++x){
      const int idx=y*10+x;
      const bool col=(idx<colouredCoarse);
      spec.coarse[4*idx]=col?255:0;spec.coarse[4*idx+1]=0;spec.coarse[4*idx+2]=0;spec.coarse[4*idx+3]=255;
      for(int dy=0;dy<2;++dy)for(int dx=0;dx<2;++dx){
       const int fi=((2*y+dy)*20+(2*x+dx))*4;
       spec.full[fi]=col?255:0;spec.full[fi+1]=0;spec.full[fi+2]=0;spec.full[fi+3]=255;
      }
     }
     return buildCustomTemplates(20,10,{spec});
    };
    const auto paintSquare=[](Canvas& cv,int x0,int y0){
     for(int y=y0;y<y0+20;++y)for(int x=x0;x<x0+20;++x){
      char* o=cv.rgb.data()+3*(y*cv.width+x);
      o[0]=char(255);o[1]=0;o[2]=0;
     }
    };
    Canvas oneCand(80,80,Rgb{255,255,255});
    paintSquare(oneCand,30,30);
    Canvas threeCands(200,80,Rgb{255,255,255});
    paintSquare(threeCands,20,30);paintSquare(threeCands,80,30);paintSquare(threeCands,140,30);
    EmojiOptions loose;loose.distance=0.5;loose.stretchedDistance=0.5;loose.relativeDistance=0.9;
    {
     const QByteArray blob65=makeSharePack(65);
     EmojiTemplates t65;
     QVERIFY(t65.load(reinterpret_cast<const uint8_t*>(blob65.constData()),blob65.size()));
     QVERIFY(findEmoji(oneCand.view(),t65,loose).hits.isEmpty());
     const auto cached65=findEmoji(threeCands.view(),t65,loose);
     QCOMPARE(cached65.candidates,3);
     QVERIFY(cached65.hits.isEmpty());
    }
    {
     const QByteArray blob66=makeSharePack(66);
     EmojiTemplates t66;
     QVERIFY(t66.load(reinterpret_cast<const uint8_t*>(blob66.constData()),blob66.size()));
     QCOMPARE(findEmoji(oneCand.view(),t66,loose).hits.size(),qsizetype(1));
     const auto cached66=findEmoji(threeCands.view(),t66,loose);
     QCOMPARE(cached66.candidates,3);
     QCOMPARE(cached66.hits.size(),qsizetype(3));
    }
   }
   // Plain shape as index 0 suppresses the tied emoji at index 1.
   {
    CustomTemplateSpec s0=a;s0.shape=true;
    CustomTemplateSpec e1=b;e1.shape=false;
    const QByteArray blob=buildCustomTemplates(20,10,{s0,e1});
    EmojiTemplates custom;
    QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
    Canvas canvas(80,80,Rgb{255,255,255});
    canvas.draw(custom,0,QRect(30,30,20,20));
    QVERIFY(findEmoji(canvas.view(),custom).hits.isEmpty());
   }
   // Wide symmetric solid bar where left/center/right 20x20 shapes tie identically:
   // smallest Box (leftmost x0=20) wins deterministically.
   {
    const QByteArray blob=buildCustomTemplates(20,10,{a});
    EmojiTemplates custom;
    QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));
    Canvas canvas(100,80,Rgb{255,255,255});
    for(int y=30;y<50;++y)for(int x=20;x<50;++x){
     char* o=canvas.rgb.data()+3*(y*100+x);
     o[0]=char(20);o[1]=char(200);o[2]=char(80);
    }
    const auto normal=findEmoji(canvas.view(),custom);
    EmojiOptions diag;diag.keepCandidates=true;
    const auto withDiag=findEmoji(canvas.view(),custom,diag);
    QVERIFY(!normal.hits.isEmpty());
    QCOMPARE(normal.hits[0].rect,QRect(20,30,20,20));
    QCOMPARE(withDiag.hits.size(),normal.hits.size());
    for(qsizetype i=0;i<normal.hits.size();++i)QCOMPARE(withDiag.hits[i].rect,normal.hits[i].rect);
   }
  }
 }
 // Verifies exact parity when multiple candidates share a 4-level laidKey bucket
 // with distinct actual backgrounds, across both cached laid_ groups (>= 3) and
 // direct-streaming groups (<= 2), including wide-box reruns.
 void emojiSameBucketDistinctBackgrounds(){
  const auto& t=EmojiTemplates::builtIn();
  const int g0=find(t,QString::fromUtf8("\U0001F602"));
  const int g1=find(t,QString::fromUtf8("\U0001F525"));
  const int g2=find(t,QString::fromUtf8("\U0001F680"));
  const int g3=find(t,QString::fromUtf8("\U0001F389"));
  const int g4=find(t,QString::fromUtf8("\U0001F44D"));
  QVERIFY(g0>=0&&g1>=0&&g2>=0&&g3>=0&&g4>=0);
  Canvas canvas(360,180,Rgb{128,128,128});
  const auto fillPanel=[&](int x0,int y0,int w,int h,Rgb bg){
   for(int y=y0;y<y0+h;++y)for(int x=x0;x<x0+w;++x){
    char* p=canvas.rgb.data()+3*(y*360+x);
    p[0]=char(bg.r);p[1]=char(bg.g);p[2]=char(bg.b);
   }
  };
  // 3 panels sharing laidKey (60,60,60): (240,240,240), (241,242,243), (243,243,243).
  fillPanel(10,10,90,70,Rgb{240,240,240});
  fillPanel(110,10,110,70,Rgb{241,242,243});
  fillPanel(230,10,110,70,Rgb{243,243,243});
  canvas.draw(t,g0,QRect(40,32,int(std::lround(20*t.aspect(g0))),20));
  const int w1=int(std::lround(20*t.aspect(g1))),w2=int(std::lround(20*t.aspect(g2)));
  canvas.draw(t,g1,QRect(136,32,w1,20));
  canvas.draw(t,g2,QRect(136+w1+1,32,w2,20));
  canvas.draw(t,g3,QRect(272,32,int(std::lround(20*t.aspect(g3))),20));
  // 2 panels comfortably inside laidKey (5,5,5): (21,21,21) with a 40x40 glyph
  // (area 1600, sorts first as group representative) and (22,22,22) with a
  // genuinely connected 40x20 glued pair (area ~800, sorts second so pending-box
  // streaming runs on candidate 2 of a 2-candidate streaming group).
  fillPanel(10,95,120,76,Rgb{21,21,21});
  fillPanel(145,95,130,76,Rgb{22,22,22});
  canvas.draw(t,g4,QRect(44,112,int(std::lround(40*t.aspect(g4))),40));
  const int w0=int(std::lround(20*t.aspect(g0)));
  canvas.draw(t,g0,QRect(184,122,w0,20));
  canvas.draw(t,g1,QRect(184+w0,122,w1,20));
  for(int y=130;y<134;++y)for(int x=184+w0-2;x<184+w0+2;++x){
   char* o=canvas.rgb.data()+3*(y*360+x);o[0]=char(245);o[1]=char(190);o[2]=char(40);
  }

  const auto normal=findEmoji(canvas.view(),t);
  EmojiOptions diag;diag.keepCandidates=true;
  const auto withDiag=findEmoji(canvas.view(),t,diag);
  QVERIFY(!normal.cut);
  QVERIFY(!withDiag.cut);
  QVERIFY(normal.candidates<normal.hits.size());
  QCOMPARE(normal.hits.size(),qsizetype(7));
  QCOMPARE(withDiag.hits.size(),normal.hits.size());
  for(qsizetype i=0;i<normal.hits.size();++i){
   QCOMPARE(withDiag.hits[i].text,normal.hits[i].text);
   QCOMPARE(withDiag.hits[i].style,normal.hits[i].style);
   QCOMPARE(withDiag.hits[i].rect,normal.hits[i].rect);
   QVERIFY(std::abs(withDiag.hits[i].distance-normal.hits[i].distance)<1e-6);
  }

  // Deterministic S3 regression: prove pending-box matching on candidate 2 of a
  // 2-candidate streaming group keeps candidate 1's representative background
  // (bg1=13 vs bg2=14, both comfortably inside laidKey (3,3,3) = [12, 16)).
  // RIGHT has 28% opaque red and 72% opaque grey (42,42,42):
  //   - on bg2=14: |42-14|=28 (NOT ink) -> laid colour share = 1.00 (matches)
  //   - on bg1=13: |42-13|=29 (grey ink) -> laid colour share = 0.28 (filtered out)
  {
   CustomTemplateSpec bigSpec;
   bigSpec.text=QByteArrayLiteral("BIG");
   bigSpec.coarse.resize(10*10*4);bigSpec.full.resize(20*20*4);
   for(int i=0;i<100;++i){bigSpec.coarse[4*i]=30;bigSpec.coarse[4*i+1]=200;bigSpec.coarse[4*i+2]=60;bigSpec.coarse[4*i+3]=255;}
   for(int i=0;i<400;++i){bigSpec.full[4*i]=30;bigSpec.full[4*i+1]=200;bigSpec.full[4*i+2]=60;bigSpec.full[4*i+3]=255;}

   CustomTemplateSpec leftSpec;
   leftSpec.text=QByteArrayLiteral("LEFT");
   leftSpec.coarse.resize(10*10*4);leftSpec.full.resize(20*20*4);
   for(int i=0;i<100;++i){leftSpec.coarse[4*i]=20;leftSpec.coarse[4*i+1]=80;leftSpec.coarse[4*i+2]=240;leftSpec.coarse[4*i+3]=255;}
   for(int i=0;i<400;++i){leftSpec.full[4*i]=20;leftSpec.full[4*i+1]=80;leftSpec.full[4*i+2]=240;leftSpec.full[4*i+3]=255;}

   CustomTemplateSpec rightSpec;
   rightSpec.text=QByteArrayLiteral("RIGHT");
   rightSpec.coarse.resize(10*10*4);rightSpec.full.resize(20*20*4);
   for(int y=0;y<10;++y)for(int x=0;x<10;++x){
    const int i=(y*10+x)*4;
    const bool red=(y==0||y==9||x==0);
    rightSpec.coarse[i]=red?255:42;rightSpec.coarse[i+1]=red?0:42;rightSpec.coarse[i+2]=red?0:42;rightSpec.coarse[i+3]=255;
   }
   for(int y=0;y<20;++y)for(int x=0;x<20;++x){
    const int i=(y*20+x)*4;
    const bool red=(y<2||y>=18||x<2);
    rightSpec.full[i]=red?255:42;rightSpec.full[i+1]=red?0:42;rightSpec.full[i+2]=red?0:42;rightSpec.full[i+3]=255;
   }

   const QByteArray blob=buildCustomTemplates(20,10,{bigSpec,leftSpec,rightSpec});
   EmojiTemplates custom;
   QVERIFY(custom.load(reinterpret_cast<const uint8_t*>(blob.constData()),blob.size()));

   const auto fillRect=[](Canvas& cv,int x0,int y0,int w,int h,Rgb bg){
    for(int y=y0;y<y0+h;++y)for(int x=x0;x<x0+w;++x){
     char* p=cv.rgb.data()+3*(y*cv.width+x);p[0]=char(bg.r);p[1]=char(bg.g);p[2]=char(bg.b);
    }
   };

   // 1) Glued LEFT+RIGHT alone on bg2=14: 1 wide candidate splits via pending into 2 hits (LEFT + RIGHT).
   {
    Canvas aloneCv(120,80,Rgb{14,14,14});
    aloneCv.draw(custom,1,QRect(40,30,20,20));
    aloneCv.draw(custom,2,QRect(60,30,20,20));
    const auto alone=findEmoji(aloneCv.view(),custom);
    QCOMPARE(alone.candidates,1);
    QCOMPARE(alone.hits.size(),qsizetype(2));
    QCOMPARE(alone.hits[0].text,QStringLiteral("LEFT"));
    QCOMPARE(alone.hits[1].text,QStringLiteral("RIGHT"));
   }

   // 2) Two-candidate streaming group in bucket (3,3,3):
   //    candidate 0 = 48x48 BIG on bg1=13 (area 2304, sorts first -> representative bg=13),
   //    candidate 1 = 40x20 LEFT+RIGHT on bg2=14 (area 800, sorts second -> pending split MUST keep repBg=13).
   //    Reverting representative-bg propagation would match RIGHT (3 hits instead of 2).
   {
    Canvas streamCv(260,120,Rgb{128,128,128});
    fillRect(streamCv,10,10,110,100,Rgb{13,13,13});
    fillRect(streamCv,135,10,115,100,Rgb{14,14,14});
    streamCv.draw(custom,0,QRect(40,36,48,48));
    streamCv.draw(custom,1,QRect(172,50,20,20));
    streamCv.draw(custom,2,QRect(192,50,20,20));
    const auto streamRes=findEmoji(streamCv.view(),custom);
    EmojiOptions diagOpt;diagOpt.keepCandidates=true;
    const auto streamDiag=findEmoji(streamCv.view(),custom,diagOpt);
    QCOMPARE(streamRes.candidates,2);
    QCOMPARE(streamRes.hits.size(),qsizetype(2));
    QCOMPARE(streamRes.hits[0].text,QStringLiteral("BIG"));
    QCOMPARE(streamRes.hits[1].text,QStringLiteral("LEFT"));
    QCOMPARE(streamDiag.hits.size(),streamRes.hits.size());
    for(qsizetype i=0;i<streamRes.hits.size();++i)QCOMPARE(streamDiag.hits[i].text,streamRes.hits[i].text);
   }

   // 3) Three-candidate cached laid_ group in the same bucket (3,3,3) produces the exact same outcome
   //    for the glued pair on bg2=14 (BIG, BIG, LEFT — RIGHT excluded under repBg=13).
   {
    Canvas cachedCv(380,120,Rgb{128,128,128});
    fillRect(cachedCv,10,10,110,100,Rgb{13,13,13});
    fillRect(cachedCv,130,10,110,100,Rgb{13,13,13});
    fillRect(cachedCv,250,10,120,100,Rgb{14,14,14});
    cachedCv.draw(custom,0,QRect(40,36,48,48));
    cachedCv.draw(custom,0,QRect(160,36,48,48));
    cachedCv.draw(custom,1,QRect(290,50,20,20));
    cachedCv.draw(custom,2,QRect(310,50,20,20));
    const auto cachedRes=findEmoji(cachedCv.view(),custom);
    QCOMPARE(cachedRes.candidates,3);
    QCOMPARE(cachedRes.hits.size(),qsizetype(3));
    QCOMPARE(cachedRes.hits[0].text,QStringLiteral("BIG"));
    QCOMPARE(cachedRes.hits[1].text,QStringLiteral("BIG"));
    QCOMPARE(cachedRes.hits[2].text,QStringLiteral("LEFT"));
   }
  }
 }
 // An emoji goes where the line reads past it: between two words of a
 // right-to-left line in their logical order, after the one word of a
 // right-to-left line when it stands left of it, inside a left-to-right run of
 // a right-to-left paragraph as that run reads, and at the run's edges as the
 // paragraph reads.
 void emojiFollowTheLineDirection(){
  const QString face=QString::fromUtf8("\U0001F602");
  const auto place=[&](bool rightToLeft,const QList<Word>& words,int x=60){
   Recognition job;job.lines={{QRect(0,10,260,20),0,0,rightToLeft}};job.words=words;
   placeEmoji(job,{{face,QRect(x,10,20,20),0.02,0}});
   return copiedText(job);
  };
  const auto hebrew=[](const char* text,int x){return word(QString::fromUtf8(text),{QRect(x,12,30,16)},95);};
  QCOMPARE(place(true,{hebrew("\u05D0\u05D1\u05D2",100),hebrew("\u05D3\u05D4\u05D5",20)}),QString::fromUtf8("\u05D0\u05D1\u05D2 ")+face+QString::fromUtf8(" \u05D3\u05D4\u05D5"));
  QCOMPARE(place(true,{hebrew("\u05D0\u05D1\u05D2",100)}),QString::fromUtf8("\u05D0\u05D1\u05D2 ")+face);
  QCOMPARE(place(true,{word("foo",{QRect(20,12,30,16)},95),word("bar",{QRect(100,12,30,16)},95)}),"foo "+face+" bar");
  // Hebrew A (right), "foo bar" (a left-to-right run), Hebrew B (left), in Tesseract's order A foo bar B.
  const auto a=QString::fromUtf8("\u05D0\u05D1\u05D2"),b=QString::fromUtf8("\u05D3\u05D4\u05D5");
  const QList<Word> mixed{hebrew("\u05D0\u05D1\u05D2",220),word("foo",{QRect(70,12,30,16)},95),word("bar",{QRect(140,12,30,16)},95),hebrew("\u05D3\u05D4\u05D5",0)};
  QCOMPARE(place(true,mixed,112),a+" foo "+face+" bar "+b);   // inside the run, nearer bar
  QCOMPARE(place(true,mixed,40),a+" foo bar "+face+" "+b);    // left of the run: after it
  QCOMPARE(place(true,mixed,190),a+" "+face+" foo bar "+b);   // right of the run: before it
  // Touching the run's edge on the page joins the word next to it in that order.
  QCOMPARE(place(true,mixed,50),a+" foo bar"+face+" "+b);
  QCOMPARE(place(true,mixed,170),a+" "+face+"foo bar "+b);
  // A row of emoji on a line of its own stays one line, however long.
  Recognition row;row.lines={{QRect(0,10,60,20),0,0,false}};row.words={word("Hi",{QRect(0,12,20,16)},95)};
  QList<EmojiHit> five;for(int i=0;i<5;++i)five.append({face,QRect(22*i,50,20,20),0.02,0});
  placeEmoji(row,five);
  QCOMPARE(copiedText(row),"Hi\n"+face.repeated(5));
  // ...also with a line of text beside the row.
  Recognition beside;beside.lines={{QRect(160,50,40,20),0,0,false}};beside.words={word("text",{QRect(160,52,40,16)},95)};
  QList<EmojiHit> fiveMore;for(int i=0;i<5;++i)fiveMore.append({face,QRect(22*i,50,20,20),0.02,0});
  placeEmoji(beside,fiveMore);
  QCOMPARE(copiedText(beside),"text\n"+face.repeated(5));
  // Between two columns, an emoji goes with the nearer one as recognition
  // left it, not with a line an earlier emoji drew towards it.
  Recognition columns;columns.lines={{QRect(0,10,40,20),0,0,false},{QRect(120,10,40,20),0,0,false}};
  auto right=word("right",{QRect(120,12,40,16)},95);right.line=1;
  columns.words={word("left",{QRect(0,12,40,16)},95),right};
  placeEmoji(columns,{{face,QRect(43,10,20,20),0.02,0},{face,QRect(79,10,20,20),0.02,0}});
  QCOMPARE(copiedText(columns),"left"+face+"\n"+face+" right");
 }
 // #1929: a token band is read in its words' run of text, not across the
 // screen: its columns grow from its words to the first gap between runs of
 // text, never through a word, and never past the image.
 void tokenBandsKeepTheirRunOfText(){
  const auto bands=tokenLines({{QRect(300,104,100,12),20},{QRect(10,100,200,12),50}},200);
  QCOMPARE(bands.size(),qsizetype(1));
  QCOMPARE(bands[0].left,10);QCOMPARE(bands[0].right,400);QCOMPARE(bands[0].tallest,12);
  // Two runs of words on dark paper, 600 px apart; words 40 px, spaces 8 px.
  const int width=2000,height=40,paper=30;
  QByteArray grey(width*height,char(paper));
  const auto word=[&](int x0){for(int y=12;y<26;++y)for(int x=x0;x<x0+40;++x)grey[y*width+x]=char(200);};
  for(int x=100;x<700;x+=48)word(x);    // first run: [100, 716)
  for(int x=1300;x<1700;x+=48)word(x);  // second run: [1300, 1724)
  const GreyView view{reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width};
  // A token in the middle of the first run: the whole run and the gap's first columns, no more.
  const auto [left,right]=tokenColumns(view,{8,30,false},388,428,paper,48,10);
  QVERIFY2(left<=100&&left>=80,qPrintable(QString::number(left)));
  QVERIFY2(right>=716&&right<=736,qPrintable(QString::number(right)));
  // Columns starting inside a word go on to the run's ends, never cutting it.
  const auto [l2,r2]=tokenColumns(view,{8,30,false},1350,1360,paper,0,10);
  QVERIFY2(l2<=1300&&l2>=1280,qPrintable(QString::number(l2)));QVERIFY2(r2>=1724&&r2<=1744,qPrintable(QString::number(r2)));
  // At the edges, the image's.
  const auto [l3,r3]=tokenColumns(view,{8,30,false},0,width,paper,48,10);
  QCOMPARE(l3,0);QCOMPARE(r3,width);
 }
 // #1929: the faster CPUs of a machine of mixed cores, from fake sysfs trees.
 void fasterCpusOfMixedMachines(){
  QCOMPARE(cpuList("0-3,8,10-11\n"),(QList<int>{0,1,2,3,8,10,11}));
  QCOMPARE(cpuList("3,1-2,2"),(QList<int>{1,2,3}));
  QVERIFY(cpuList("").isEmpty());QVERIFY(cpuList("1-x").isEmpty());QVERIFY(cpuList("4-2").isEmpty());QVERIFY(cpuList("1-2-3").isEmpty());
  const auto tree=[](const QString& root,const QList<std::pair<QString,QByteArray>>& files){
   for(const auto& [path,text]:files){
    QDir().mkpath(QFileInfo(root+'/'+path).path());
    QFile f(root+'/'+path);QVERIFY(f.open(QIODevice::WriteOnly));f.write(text);
   }
  };
  const auto cpus=[](int n,const QString& file,const std::function<QByteArray(int)>& value){
   QList<std::pair<QString,QByteArray>> out;
   for(int c=0;c<n;++c)out.append({QStringLiteral("system/cpu/cpu%1/").arg(c)+file,value(c)});
   return out;
  };
  {  // Intel hybrid: cpu_core and cpu_atom.
   QTemporaryDir d;
   tree(d.path(),{{"cpu_core/cpus","0-7\n"},{"cpu_atom/cpus","8-15\n"}});
   QCOMPARE(performanceCpus(d.path()),(QList<int>{0,1,2,3,4,5,6,7}));
  }
  {  // An Intel machine of one kind lists cpu_core only.
   QTemporaryDir d;
   tree(d.path(),{{"cpu_core/cpus","0-7\n"}});
   QVERIFY(performanceCpus(d.path()).isEmpty());
  }
  {  // AMD mixed (Ryzen 5 8500GE): highest_perf 196 and 144, the same maximum frequency.
   QTemporaryDir d;
   tree(d.path(),cpus(12,"acpi_cppc/highest_perf",[](int c){return QByteArray(c%6==0||c%6==4?"196\n":"144\n");}));
   tree(d.path(),cpus(12,"cpufreq/cpuinfo_max_freq",[](int){return QByteArray("5088520\n");}));
   QCOMPARE(performanceCpus(d.path()),(QList<int>{0,4,6,10}));
  }
  {  // AMD uniform with preferred cores: rankings a few points apart.
   QTemporaryDir d;
   tree(d.path(),cpus(16,"acpi_cppc/highest_perf",[](int c){return QByteArray::number(196+5*(c%8));}));
   QVERIFY(performanceCpus(d.path()).isEmpty());
  }
  {  // Without CPPC: grouped by maximum frequency (big and little).
   QTemporaryDir d;
   tree(d.path(),cpus(8,"cpufreq/cpuinfo_max_freq",[](int c){return QByteArray(c<4?"2000000":"3200000");}));
   QCOMPARE(performanceCpus(d.path()),(QList<int>{4,5,6,7}));
  }
  {  // Uniform frequencies.
   QTemporaryDir d;
   tree(d.path(),cpus(4,"cpufreq/cpuinfo_max_freq",[](int){return QByteArray("3100000");}));
   QVERIFY(performanceCpus(d.path()).isEmpty());
  }
  {  // One CPU without the value (offline, unreadable): not told.
   QTemporaryDir d;
   tree(d.path(),cpus(7,"cpufreq/cpuinfo_max_freq",[](int c){return QByteArray(c<4?"2000000":"3200000");}));
   QDir().mkpath(d.path()+"/system/cpu/cpu7");
   QVERIFY(performanceCpus(d.path()).isEmpty());
   QFile unreadable(d.path()+"/system/cpu/cpu7/cpufreq/cpuinfo_max_freq");
   QDir().mkpath(d.path()+"/system/cpu/cpu7/cpufreq");QVERIFY(unreadable.open(QIODevice::WriteOnly));unreadable.write("3200000");unreadable.close();
   unreadable.setPermissions({});
   if(!QFile(unreadable.fileName()).open(QIODevice::ReadOnly))QVERIFY(performanceCpus(d.path()).isEmpty());
  }
  {  // No sysfs at all.
   QTemporaryDir d;
   QVERIFY(performanceCpus(d.path()+"/missing").isEmpty());
   QVERIFY(preferredCpus({0,1,2,3,4,5,6,7},d.path()+"/missing").isEmpty());
  }
  // Kept to the faster CPUs only with four physical cores of them, and slower
  // ones allowed too.
  {  // Intel hybrid: 4 P cores with SMT (0-7), 8 E cores (8-15).
   QTemporaryDir d;
   tree(d.path(),{{"cpu_core/cpus","0-7\n"},{"cpu_atom/cpus","8-15\n"}});
   tree(d.path(),cpus(16,"topology/core_id",[](int c){return QByteArray::number(c<8?c/2:c);}));
   tree(d.path(),cpus(16,"topology/physical_package_id",[](int){return QByteArray("0");}));
   QList<int> all;for(int c=0;c<16;++c)all.append(c);
   QCOMPARE(preferredCpus(all,d.path()),(QList<int>{0,1,2,3,4,5,6,7}));
   QVERIFY(preferredCpus({0,1,2,3,8,9},d.path()).isEmpty());          // two P cores allowed
   QVERIFY(preferredCpus({0,1,2,3,4,5,6,7},d.path()).isEmpty());      // no E core allowed: nothing to prefer over
   QCOMPARE(preferredCpus({0,2,4,6,8},d.path()),(QList<int>{0,2,4,6})); // one thread of each P core
  }
  {  // The 8500GE: its faster kind is two cores, four logical CPUs.
   QTemporaryDir d;
   tree(d.path(),cpus(12,"acpi_cppc/highest_perf",[](int c){return QByteArray(c%6==0||c%6==4?"196\n":"144\n");}));
   tree(d.path(),cpus(12,"topology/core_id",[](int c){return QByteArray::number(c%6);}));
   tree(d.path(),cpus(12,"topology/physical_package_id",[](int){return QByteArray("0");}));
   QList<int> all;for(int c=0;c<12;++c)all.append(c);
   QVERIFY(preferredCpus(all,d.path()).isEmpty());
  }
  {  // Without topology the cores cannot be counted: every CPU (Sol on #1933).
   QTemporaryDir d;
   tree(d.path(),cpus(8,"cpufreq/cpuinfo_max_freq",[](int c){return QByteArray(c<4?"2000000":"3200000");}));
   QVERIFY(preferredCpus({0,1,2,3,4,5,6,7},d.path()).isEmpty());
   tree(d.path(),cpus(8,"topology/core_id",[](int c){return QByteArray::number(c);}));
   tree(d.path(),cpus(8,"topology/physical_package_id",[](int){return QByteArray("0");}));
   QCOMPARE(preferredCpus({0,1,2,3,4,5,6,7},d.path()),(QList<int>{4,5,6,7}));
  }
 }
 // #1937: the memory budget is today's with Unhinged mode off, and grows with the
 // engines within half the free memory with it on.
 void unhingedMemoryBudgetsScaleWithinFreeMemory(){
  constexpr qint64 mib=1024*1024;
  for(const qint64 free:{qint64(-1),qint64(64)*mib,qint64(32768)*mib}){const auto off=memoryBudgets(false,12,free);QCOMPARE(off.base,320*mib);QCOMPARE(off.ceiling,384*mib);}
  const auto big=memoryBudgets(true,12,qint64(16384)*mib);QCOMPARE(big.base,(128+64*12)*mib);QCOMPARE(big.ceiling,big.base+64*mib);
  // The ceiling, with other languages' 64 MiB, stays within half the free memory.
  QCOMPARE(memoryBudgets(true,12,qint64(1200)*mib).base,536*mib);QCOMPARE(memoryBudgets(true,12,qint64(1200)*mib).ceiling,600*mib);
  // RLIMIT_DATA (1.5 times the ceiling) stays within an inherited 768 MiB hard limit: 512 MiB.
  QCOMPARE(memoryBudgets(true,8,qint64(16384)*mib,768*mib).ceiling,512*mib);QCOMPARE(memoryBudgets(false,8,qint64(16384)*mib,768*mib).ceiling,384*mib);
  QCOMPARE(memoryBudgets(true,12,qint64(400)*mib).base,320*mib);
  QCOMPARE(memoryBudgets(true,2,qint64(16384)*mib).base,320*mib);
  QCOMPARE(memoryBudgets(true,12,-1).base,320*mib);
 }
 void refusesInputOverTheLimit(){
  QCOMPARE(plan(4900,4900,lines(4900,4900,12,4),{}).error,QStringLiteral("input_excessive"));
  QVERIFY(plan(4898,4898,lines(4898,4898,12,4),{}).error.isEmpty());
 }
};
QTEST_APPLESS_MAIN(OcrLogic)
#include "test_ocr_logic.moc"
