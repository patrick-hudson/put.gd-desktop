#include "core/SpellingLine.h"
#include <QImage>
#include <QTest>
#include <algorithm>
#include <cmath>

using namespace putgd;

// #3220: the red line under a misspelt word, taken out of the copy that text recognition reads.
namespace {
// One period of the line as LibreOffice draws it on a real desktop: how strongly it covers each pixel, in percent.
constexpr int wave[4][8]={{0,4,68,96,67,4,0,0},{2,71,61,6,62,70,2,0},{62,70,2,0,2,71,61,6},{70,4,0,0,0,4,71,96}};
struct Page {QImage plain,lined;};
QRgb mix(QRgb under,QRgb over,int percent){
 const auto one=[&](int a,int b){return int(std::lround(a+(b-a)*percent/100.0));};
 return qRgb(one(qRed(under),qRed(over)),one(qGreen(under),qGreen(over)),one(qBlue(under),qBlue(over)));
}
void underline(QImage& image,int x,int y,int width,QRgb red){
 for(int row=0;row<4;++row)for(int k=0;k<width;++k)image.setPixel(x+k,y+row,mix(image.pixel(x+k,y+row),red,wave[row][k%8]));
}
// Bars with colored edges that stand like letters on the line's rows, some with a tail through it.
void letters(QImage& image,int x,int y,int width,QRgb ink){
 const auto paper=image.pixel(0,0);
 for(int k=2,n=0;k+3<width;k+=5+n%4,++n){
  const int low=y+(n%5==3?4:2);
  for(int row=y-9;row<low;++row){image.setPixel(x+k,row,mix(paper,qRgb(249,183,98),n%2?80:0));image.setPixel(x+k+1,row,ink);image.setPixel(x+k+2,row,mix(paper,qRgb(98,183,249),n%2?80:0));}
 }
}
Page page(QRgb paper,QRgb ink,QRgb red,const QList<QRect>& words){
 QImage image(420,300,QImage::Format_RGB32);image.fill(paper);
 for(const auto& word:words)letters(image,word.x(),word.y(),word.width(),ink);
 Page out{image,image};
 for(const auto& word:words)underline(out.lined,word.x(),word.y(),word.width(),red);
 return out;
}
QList<SpellingLines::Patch> clean(const QImage& image,int strip=256){
 SpellingLines lines(image.height());
 for(int y=0;y<image.height();y+=strip)lines.add(image.copy(0,y,image.width(),std::min(strip,image.height()-y)));
 return lines.clean();
}
QImage cleaned(QImage image,int strip=256){
 for(const auto& [at,pixels]:clean(image,strip))for(int y=0;y<pixels.height();++y)for(int x=0;x<pixels.width();++x)image.setPixel(at.x()+x,at.y()+y,pixels.pixel(x,y));
 return image;
}
// The mean difference of the pixels that the line changed.
double off(const Page& page,const QImage& image){
 double sum=0;int count=0;
 for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x){
  const auto a=page.plain.pixel(x,y),b=image.pixel(x,y);if(a==b&&a==page.lined.pixel(x,y))continue;
  sum+=std::max({std::abs(qRed(a)-qRed(b)),std::abs(qGreen(a)-qGreen(b)),std::abs(qBlue(a)-qBlue(b))});++count;
 }
 return count?sum/count:0;
}
}

class SpellingLineTest final:public QObject {
 Q_OBJECT
private slots:
 void aLineIsTakenOut_data(){
  QTest::addColumn<QRgb>("paper");QTest::addColumn<QRgb>("ink");QTest::addColumn<QRgb>("red");QTest::addColumn<int>("strip");
  const auto white=qRgb(255,255,255),black=qRgb(20,20,20),pure=qRgb(255,0,0);
  QTest::newRow("on white")<<white<<black<<pure<<256;
  QTest::newRow("on grey")<<qRgb(204,204,204)<<black<<pure<<256;
  QTest::newRow("on black")<<qRgb(30,30,30)<<qRgb(220,220,220)<<qRgb(241,76,76)<<256;
  QTest::newRow("another red")<<white<<black<<qRgb(224,27,36)<<256;
  // The words are at 60, 120 and 252: every way a strip can cut them.
  for(const int strip:{1,7,61,62,63,122,253,254})QTest::newRow(qPrintable(QStringLiteral("strips of %1").arg(strip)))<<white<<black<<pure<<strip;
 }
 void aLineIsTakenOut(){
  QFETCH(QRgb,paper);QFETCH(QRgb,ink);QFETCH(QRgb,red);QFETCH(int,strip);
  // The last one is too short to learn the pattern from.
  const auto made=page(paper,ink,red,{{20,60,210,4},{33,120,150,4},{260,60,120,4},{20,252,160,4},{250,252,21,4}});
  QVERIFY(off(made,made.lined)>40);
  const auto result=cleaned(made.lined,strip);
  QVERIFY2(off(made,result)<14,qPrintable(QString::number(off(made,result))));
  QCOMPARE(clean(made.lined,strip).size(),5);
  // Nothing outside the lines' own rows changes.
  for(int y=0;y<result.height();++y)if((y<58||y>65)&&(y<118||y>125)&&(y<250||y>257))for(int x=0;x<result.width();++x)QCOMPARE(result.pixel(x,y),made.lined.pixel(x,y));
 }
 void aLongLineOfSeveralWordsUsesWhatAShorterOneTaught(){
  // Each word starts the line anew, so the long line as a whole repeats nothing.
  const auto made=page(qRgb(255,255,255),qRgb(20,20,20),qRgb(255,0,0),{{20,60,90,4},{113,60,70,4},{186,60,61,4},{20,120,130,4}});
  const auto result=cleaned(made.lined);
  QVERIFY2(off(made,result)<14,qPrintable(QString::number(off(made,result))));
  QCOMPARE(clean(made.lined).size(),2);
 }
 void lettersMayHideThePaperAboveALine(){
  auto made=page(qRgb(255,255,255),qRgb(20,20,20),qRgb(255,0,0),{{20,60,210,4},{33,120,150,4}});
  for(int x=33;x<183;++x){const auto foot=qRgb(x*37%90,x*53%90,x*29%90);made.plain.setPixel(x,119,foot);made.lined.setPixel(x,119,foot);}
  const auto result=cleaned(made.lined);
  QVERIFY2(off(made,result)<14,qPrintable(QString::number(off(made,result))));
  QCOMPARE(clean(made.lined).size(),2);
 }
 void cleaningStopsWhenAsked(){
  const auto made=page(qRgb(255,255,255),qRgb(20,20,20),qRgb(255,0,0),{{20,60,210,4},{33,120,150,4}});
  const auto asked=[&](int allowed){
   SpellingLines lines(made.lined.height());lines.add(made.lined);int count=0;
   const bool none=lines.clean([&]{return ++count>allowed;}).isEmpty();
   return std::pair{none,count};
  };
  const auto [none,all]=asked(1000000);
  QVERIFY(!none);QVERIFY(all>10);
  // Wherever it is told to stop, it gives nothing back and doesn't ask again.
  for(int allowed=0;allowed<all;++allowed)QCOMPARE(asked(allowed),(std::pair{true,allowed+1}));
 }
 void aPictureFullOfLinesHasALimit(){
  QImage image(2000,4800,QImage::Format_RGB32);image.fill(Qt::white);
  for(int y=4;y<4800;y+=12)underline(image,10,y,1980,qRgb(255,0,0));
  qint64 pixels=0;const auto patches=clean(image);for(const auto& patch:patches)pixels+=qint64(patch.pixels.width())*patch.pixels.height();
  QVERIFY(patches.size()>100&&patches.size()<400);QVERIFY(pixels<3000000);
 }
 void otherRedStays_data(){
  QTest::addColumn<QImage>("image");
  QImage white(420,300,QImage::Format_RGB32);white.fill(Qt::white);const auto red=qRgb(255,0,0);
  QTest::newRow("nothing")<<white;
  {auto image=white;letters(image,20,60,200,red);QTest::newRow("red letters")<<image;}
  {auto image=white;letters(image,20,60,200,qRgb(20,20,20));for(int x=20;x<220;++x)for(int y=61;y<63;++y)image.setPixel(x,y,red);QTest::newRow("a straight line")<<image;}
  {auto image=white;for(int x=20;x<220;++x)if(x%10<6)for(int y=61;y<63;++y)image.setPixel(x,y,red);QTest::newRow("a dashed line")<<image;}
  {auto image=white;for(int x=20;x<220;++x)for(int y=61;y<65;++y)if((x/3+y)%5)image.setPixel(x,y,qRgb(255,(x*37+y*11)%120,(x*37+y*11)%120));QTest::newRow("an uneven red bar")<<image;}
  // A chart's line goes up and down too, but never the same way twice.
  {auto image=white;double y=62;for(int x=20;x<320;++x){y=std::clamp(y+std::sin(x*x*0.013)*1.4,60.0,66.0);image.setPixel(x,int(y),red);image.setPixel(x,int(y)+1,red);}QTest::newRow("a chart")<<image;}
  // A logo: a wave would find its red in it, but no paper.
  {auto image=white;for(int x=20;x<90;++x)for(int y=40;y<110;++y)image.setPixel(x,y,qRgb(255,(x-20)*2+(y%7)*9,(y-40)*3));for(int x=30;x<80;++x)for(int y=70;y<76;++y)image.setPixel(x,y,qRgb(255,x%16*14,x%16*14));QTest::newRow("a picture")<<image;}
  // A dark photo: its shades are close, but only one row has a color that could be paper.
  {auto image=white;for(int y=40;y<90;++y)for(int x=0;x<420;++x){const int shade=y==65?24:20+(x*5+y*3)%9;image.setPixel(x,y,qRgb(shade,shade,shade));}
   underline(image,20,62,200,red);QTest::newRow("a photo")<<image;}
 }
 void otherRedStays(){
  QFETCH(QImage,image);
  QVERIFY(clean(image).isEmpty());
 }
};

QTEST_GUILESS_MAIN(SpellingLineTest)
#include "test_spelling_line.moc"
