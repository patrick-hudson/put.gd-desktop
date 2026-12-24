#include "core/SanitizedPng.h"
#include "editor/EditDocument.h"
#include "editor/EditorCommands.h"
#include "core/CaptureStyleRender.h"
#include "editor/HighlightFilter.h"
#include <QBuffer>
#include <QColorSpace>
#include <QFontDatabase>
#include <QFontInfo>
#include <QImageWriter>
#include <QPainter>
#include <QRandomGenerator>
#include <QRawFont>
#include <QScopeGuard>
#include <QTest>
#include <QtEndian>
#include <cmath>
#include <thread>
using namespace putgd;using namespace putgd::editor;

namespace {
QImage noise(QSize size,quint32 seed,QImage::Format format=QImage::Format_RGB32){
 QImage image(size,format);QRandomGenerator random(seed);
 for(int y=0;y<size.height();++y){auto* line=reinterpret_cast<QRgb*>(image.scanLine(y));for(int x=0;x<size.width();++x)line[x]=format==QImage::Format_RGB32?(random.generate()|0xff000000U):random.generate();}
 return image;
}
// Identical outside `mask`, different everywhere inside it.
QImage secretVariant(const QImage& base,const QRect& mask,quint32 seed){
 auto image=base.copy();QRandomGenerator random(seed);
 for(int y=mask.top();y<=mask.bottom();++y)for(int x=mask.left();x<=mask.right();++x)image.setPixel(x,y,(random.generate()|0xff000000U)^image.pixel(x,y));
 return image;
}
QImage fixture(const char* name){QImage image(QString(PUTGD_TEST_FIXTURES)+"/"+name);return image.convertToFormat(QImage::Format_RGB32);}
Shape box(Shape::Kind kind,QRect rect){Shape shape;shape.kind=kind;shape.rect=rect;if(kind==Shape::Kind::Redact)shape.color=Qt::black;if(kind==Shape::Kind::Highlight)shape.color=QColor(250,204,21);return shape;}
QByteArray chunk(const QByteArray& type,const QByteArray& data){
 QByteArray out(4,0);qToBigEndian<quint32>(quint32(data.size()),out.data());out+=type+data;
 // CRC-32 over type and data, computed independently of the inspector.
 quint32 c=0xffffffffU;for(const char byte:type+data){c^=quint8(byte);for(int k=0;k<8;++k)c=(c&1)?0xedb88320U^(c>>1):c>>1;}
 QByteArray crc(4,0);qToBigEndian<quint32>(c^0xffffffffU,crc.data());return out+crc;
}
QByteArray insertBeforeIend(QByteArray png,const QByteArray& extra){return png.insert(png.size()-12,extra);}
// Minimal valid CBDT/CBLC color bitmap font (no glyf/CFF outlines) mapping
// U+1F680 (🚀) to a teal 16x16 PNG and U+1F389 (🎉) to a lime 16x16 PNG.
QByteArray makeTestColorEmojiFont(const QString& familyName){
 auto be16=[](QByteArray& out,quint16 v){char b[2];qToBigEndian(v,b);out.append(b,2);};
 auto be32=[](QByteArray& out,quint32 v){char b[4];qToBigEndian(v,b);out.append(b,4);};
 auto solidPng=[](const QColor& c){
  QImage img(16,16,QImage::Format_ARGB32);img.fill(Qt::transparent);
  for(int y=2;y<14;++y)for(int x=2;x<14;++x)img.setPixelColor(x,y,c);
  QByteArray png;QBuffer buf(&png);buf.open(QIODevice::WriteOnly);QImageWriter(&buf,"png").write(img);return png;
 };
 const QByteArray png1=solidPng(QColor(0,188,212)),png2=solidPng(QColor(34,197,94));
 // CBDT v3.0: 4-byte header + two format-17 glyphs (5-byte SmallGlyphMetrics + u32 len + PNG).
 QByteArray cbdt;be32(cbdt,0x00030000);
 auto addGlyph=[&](const QByteArray& png){
  const quint32 off=quint32(cbdt.size())-4;
  cbdt.append(char(16)).append(char(16)).append(char(0)).append(char(16)).append(char(16));
  be32(cbdt,quint32(png.size()));cbdt.append(png);return off;
 };
 const quint32 off1=addGlyph(png1),off2=addGlyph(png2),offEnd=quint32(cbdt.size())-4;
 // CBLC v3.0: header (8) + BitmapSize (48) + IndexSubTableArray (8) + IndexSubTableFormat1 (20).
 QByteArray cblc;be32(cblc,0x00030000);be32(cblc,1);
 be32(cblc,56);be32(cblc,28);be32(cblc,1);be32(cblc,0);
 cblc.append(char(16)).append(char(0)).append(char(16)).append(QByteArray(9,0)); // hori SbitLineMetrics
 cblc.append(QByteArray(12,0)); // vert SbitLineMetrics
 be16(cblc,1);be16(cblc,2);cblc.append(char(16)).append(char(16)).append(char(32)).append(char(1));
 be16(cblc,1);be16(cblc,2);be32(cblc,8); // IndexSubTableArray[0]
 be16(cblc,1);be16(cblc,17);be32(cblc,4);be32(cblc,off1);be32(cblc,off2);be32(cblc,offEnd);
 // cmap format 12: U+1F389 -> gid 2, U+1F680 -> gid 1 (groups sorted by codepoint).
 QByteArray cmap;be16(cmap,0);be16(cmap,1);be16(cmap,3);be16(cmap,10);be32(cmap,12);
 be16(cmap,12);be16(cmap,0);be32(cmap,16+24);be32(cmap,0);be32(cmap,2);
 be32(cmap,0x1F389);be32(cmap,0x1F389);be32(cmap,2);
 be32(cmap,0x1F680);be32(cmap,0x1F680);be32(cmap,1);
 QByteArray head(54,0);
 qToBigEndian<quint32>(0x00010000,head.data()+0);qToBigEndian<quint32>(0x00010000,head.data()+4);
 qToBigEndian<quint32>(0x5F0F3CF5,head.data()+12);qToBigEndian<quint16>(0x000B,head.data()+16);
 qToBigEndian<quint16>(1024,head.data()+18);qToBigEndian<qint16>(-256,head.data()+38);
 qToBigEndian<qint16>(1024,head.data()+40);qToBigEndian<qint16>(1024,head.data()+42);
 qToBigEndian<quint16>(8,head.data()+46);qToBigEndian<qint16>(2,head.data()+48);
 QByteArray hhea(36,0);
 qToBigEndian<quint32>(0x00010000,hhea.data()+0);qToBigEndian<qint16>(900,hhea.data()+4);
 qToBigEndian<qint16>(-250,hhea.data()+6);qToBigEndian<quint16>(1024,hhea.data()+10);
 qToBigEndian<qint16>(1,hhea.data()+18);qToBigEndian<quint16>(3,hhea.data()+34);
 QByteArray hmtx;for(int i=0;i<3;++i){be16(hmtx,1024);be16(hmtx,0);}
 QByteArray maxp;be32(maxp,0x00005000);be16(maxp,3);
 QByteArray os2(96,0);
 qToBigEndian<quint16>(4,os2.data()+0);qToBigEndian<qint16>(1024,os2.data()+2);
 qToBigEndian<quint16>(400,os2.data()+4);qToBigEndian<quint16>(5,os2.data()+6);
 qToBigEndian<quint16>(0x0040,os2.data()+62);qToBigEndian<quint16>(0xFFFF,os2.data()+64);qToBigEndian<quint16>(0xFFFF,os2.data()+66);
 qToBigEndian<qint16>(900,os2.data()+68);qToBigEndian<qint16>(-250,os2.data()+70);
 qToBigEndian<quint16>(900,os2.data()+74);qToBigEndian<quint16>(250,os2.data()+76);
 QByteArray post(32,0);qToBigEndian<quint32>(0x00030000,post.data()+0);
 auto utf16be=[&](const QString& s){QByteArray b;for(const QChar ch:s)be16(b,ch.unicode());return b;};
 const QList<QPair<quint16,QByteArray>> names{{1,utf16be(familyName)},{2,utf16be("Regular")},{4,utf16be(familyName)},{6,utf16be(familyName)}};
 QByteArray name;be16(name,0);be16(name,quint16(names.size()));be16(name,quint16(6+names.size()*12));
 QByteArray nameStr;
 for(const auto& [id,bytes]:names){be16(name,3);be16(name,1);be16(name,0x0409);be16(name,id);be16(name,quint16(bytes.size()));be16(name,quint16(nameStr.size()));nameStr.append(bytes);}
 name.append(nameStr);
 const QList<QPair<QByteArray,QByteArray>> tables{{"CBDT",cbdt},{"CBLC",cblc},{"OS/2",os2},{"cmap",cmap},{"head",head},{"hhea",hhea},{"hmtx",hmtx},{"maxp",maxp},{"name",name},{"post",post}};
 QByteArray sfnt;be32(sfnt,0x00010000);be16(sfnt,quint16(tables.size()));be16(sfnt,128);be16(sfnt,3);be16(sfnt,quint16(tables.size()*16-128));
 quint32 offset=quint32(12+tables.size()*16);
 QByteArray body;
 auto checksum=[](const QByteArray& data){
  quint32 sum=0;for(qsizetype i=0;i<data.size();i+=4){quint32 w=0;for(int j=0;j<4;++j)w=(w<<8)|(i+j<data.size()?quint8(data[i+j]):0);sum+=w;}return sum;
 };
 for(const auto& [tag,data]:tables){
  sfnt.append(tag);be32(sfnt,checksum(data));be32(sfnt,offset);be32(sfnt,quint32(data.size()));
  body.append(data);while(body.size()%4)body.append('\0');offset=quint32(12+tables.size()*16+body.size());
 }
 return sfnt+body;
}
}

class EditorTest:public QObject {
 Q_OBJECT
private slots:
 void redactionRemovesSecretPixelsThroughEveryOperation_data(){
  QTest::addColumn<int>("variant");
  QTest::newRow("redact-only")<<0;QTest::newRow("blur-overlapping")<<1;QTest::newRow("blur-adjacent")<<2;
  QTest::newRow("annotations-over-mask")<<3;QTest::newRow("cropped-through-mask")<<4;QTest::newRow("all")<<5;
 }
 void redactionRemovesSecretPixelsThroughEveryOperation(){
  QFETCH(int,variant);
  const QRect mask(37,21,61,17);const auto base=noise({211,149},7);
  const auto a=secretVariant(base,mask,11),b=secretVariant(base,mask,12);
  QVERIFY(a!=b);
  auto edit=[&](const QImage& source){
   EditDocument doc(source);doc.add(box(Shape::Kind::Redact,mask));
   if(variant==1||variant==5){auto blur=box(Shape::Kind::Blur,mask.adjusted(-20,-9,25,14));blur.strength=40;doc.add(blur);}
   if(variant==2||variant==5){auto blur=box(Shape::Kind::Blur,QRect(mask.right()+1,mask.top(),30,mask.height()));blur.strength=64;doc.add(blur);}
   if(variant==3||variant==5){doc.add(box(Shape::Kind::Highlight,mask.adjusted(-5,-5,5,5)));doc.add(box(Shape::Kind::Rectangle,mask));Shape text;text.kind=Shape::Kind::Text;text.text="covered";text.rect=QRect(mask.topLeft(),QSize(60,20));doc.add(text);Shape arrow;arrow.kind=Shape::Kind::Arrow;arrow.from={0,0};arrow.to=mask.center();doc.add(arrow);}
   if(variant==4||variant==5)doc.setCrop(QRect(50,10,120,60));
   return doc;
  };
  const auto first=edit(a),second=edit(b);
  const auto renderedA=first.render(),renderedB=second.render();
  QCOMPARE(renderedA,renderedB);
  // Decoded uploads are byte-for-byte equal, not merely visually covered.
  const auto pngA=first.exportPng(),pngB=second.exportPng();QVERIFY(!pngA.isEmpty());QCOMPARE(pngA,pngB);
  if(variant==0){
   for(int y=mask.top();y<=mask.bottom();++y)for(int x=mask.left();x<=mask.right();++x)QCOMPARE(renderedA.pixel(x,y),qRgb(0,0,0));
   QCOMPARE(renderedA.pixel(mask.left()-1,mask.top()),base.pixel(mask.left()-1,mask.top()));
   QCOMPARE(renderedA.pixel(mask.right()+1,mask.bottom()),base.pixel(mask.right()+1,mask.bottom()));
  }
 }
 void tinyAndEdgeMasksCoverExactlyTheirPixels(){
  const auto base=noise({40,30},3);EditDocument doc(base);
  doc.add(box(Shape::Kind::Redact,QRect(0,0,1,1)));doc.add(box(Shape::Kind::Redact,QRect(39,29,1,1)));doc.add(box(Shape::Kind::Redact,EditDocument::clampRect(QRect(35,-5,20,8),doc.imageRect())));
  const auto out=doc.render();
  QCOMPARE(out.pixel(0,0),qRgb(0,0,0));QCOMPARE(out.pixel(39,29),qRgb(0,0,0));QCOMPARE(out.pixel(1,0),base.pixel(1,0));QCOMPARE(out.pixel(38,29),base.pixel(38,29));
  for(int x=35;x<40;++x)for(int y=0;y<3;++y)QCOMPARE(out.pixel(x,y),qRgb(0,0,0));
  QCOMPARE(out.pixel(34,0),base.pixel(34,0));QCOMPARE(out.pixel(35,3),base.pixel(35,3));
 }
 void transparencyClearsHiddenColorAndRedactionIsOpaque(){
  QImage source(20,10,QImage::Format_ARGB32);source.fill(qRgba(200,10,10,0));
  for(int x=0;x<10;++x)source.setPixel(x,5,qRgba(1,2,3,255));
  EditDocument doc(source);doc.add(box(Shape::Kind::Redact,QRect(12,1,4,4)));
  const auto out=doc.render();QVERIFY(out.hasAlphaChannel());
  QCOMPARE(out.pixel(19,9),0u);QCOMPARE(out.pixel(0,0),0u);QCOMPARE(out.pixel(3,5),qRgba(1,2,3,255));QCOMPARE(out.pixel(13,2),qRgba(0,0,0,255));
  const auto decoded=QImage::fromData(doc.exportPng(),"PNG").convertToFormat(QImage::Format_ARGB32);
  QCOMPARE(decoded.pixel(19,9),0u);QCOMPARE(decoded.pixel(13,2),qRgba(0,0,0,255));
 }
 void exportCarriesNoSourceMetadata(){
  auto source=noise({64,48},5);source.setText("Comment","CANARY-COMMENT");source.setText("Author","CANARY-AUTHOR");
  source.setColorSpace(QColorSpace(QColorSpace::DisplayP3));source.setDotsPerMeterX(1234);
  EditDocument doc(source);doc.add(box(Shape::Kind::Redact,QRect(1,1,5,5)));
  const auto png=doc.exportPng();QSize size;
  QVERIFY(!inspectSanitizedPng(png,&size));QCOMPARE(size,QSize(64,48));
  QVERIFY(!png.contains("CANARY"));QVERIFY(!png.contains("iCCP"));QVERIFY(!png.contains("tEXt"));QVERIFY(!png.contains("iTXt"));QVERIFY(!png.contains("zTXt"));
  QCOMPARE(QImage::fromData(png,"PNG").convertToFormat(QImage::Format_RGB32),doc.render());
 }
 void sanitizedPngInspectorRejectsMetadataAndTrailingData(){
  QByteArray clean;{QBuffer buffer(&clean);buffer.open(QIODevice::WriteOnly);QImageWriter writer(&buffer,"png");QVERIFY(writer.write(noise({9,7},1)));}
  QVERIFY(!inspectSanitizedPng(clean));
  for(const auto& type:{QByteArray("tEXt"),QByteArray("iTXt"),QByteArray("zTXt"),QByteArray("eXIf"),QByteArray("tIME"),QByteArray("iCCP"),QByteArray("prVt")})
   QCOMPARE(inspectSanitizedPng(insertBeforeIend(clean,chunk(type,"CANARY"))).code,QString("edit_output_invalid"));
  QCOMPARE(inspectSanitizedPng(clean+"appended").code,QString("edit_output_invalid"));
  QCOMPARE(inspectSanitizedPng(clean+clean).code,QString("edit_output_invalid"));
  auto corrupt=clean;corrupt[corrupt.size()-20]=char(corrupt[corrupt.size()-20]^0x40);QCOMPARE(inspectSanitizedPng(corrupt).code,QString("edit_output_invalid"));
  QCOMPARE(inspectSanitizedPng(clean.left(clean.size()-12)).code,QString("edit_output_invalid"));
  QCOMPARE(inspectSanitizedPng(QByteArray("GIF89a")).code,QString("edit_output_invalid"));
 }
 void snappingNeverTracesRedactedText(){
  // A word under a redaction is not text any more: no word there, and a line drag skips it.
  const auto paper=fixture("highlight-lcd-text.png");const auto whole=highlight::lineAt(paper,QPoint(60,25),{});QVERIFY(!whole.isNull());
  const auto word=highlight::wordAt(paper,QPoint(whole.left()+4,25),{});QVERIFY(!word.isNull());QVERIFY(word.left()<=whole.left()+4);  // the line's first word
  const QList<QRect> redactions{word};
  QVERIFY(highlight::wordAt(paper,word.center(),redactions).isNull());
  // The line found from a point further along starts after the redacted word (padding may touch it).
  const auto line=highlight::lineAt(paper,QPoint(300,25),redactions);QVERIFY(!line.isNull());QVERIFY2(line.left()>word.center().x(),qPrintable(QString("line %1 word %2").arg(line.left()).arg(word.center().x())));
  // A drag across the line snaps to the ink after the redaction; a drag over the redacted word alone finds no text.
  const auto snapped=highlight::snapToText(paper,QRect(40,24,440,3),redactions);QVERIFY(snapped.left()>word.center().x());QVERIFY(snapped.height()>=12);
  const QRect over(word.left(),word.top()+word.height()/2,word.width(),2);QCOMPARE(highlight::snapToText(paper,over,redactions),over);
  EditDocument doc(paper);doc.add(box(Shape::Kind::Redact,word));QJsonArray created;QString code,message;
  QVERIFY(!Commands::apply(doc,{QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","highlight"},{"at",QJsonArray{word.center().x(),word.center().y()}},{"snap","word"}}}}},created,code,message));
  QVERIFY2(message.contains("No text at that point"),qPrintable(message));
 }
 // #1362: step numbers, pen, ellipse, line and pixelate.
 void newMarksNeverRevealRedactedPixelsInAnyOrder_data(){
  QTest::addColumn<bool>("redactFirst");QTest::addColumn<bool>("cropped");
  QTest::newRow("redact-first")<<true<<false;QTest::newRow("redact-last")<<false<<false;QTest::newRow("redact-last-cropped")<<false<<true;
 }
 void newMarksNeverRevealRedactedPixelsInAnyOrder(){
  QFETCH(bool,redactFirst);QFETCH(bool,cropped);
  const QRect mask(40,30,60,24);const auto base=noise({220,160},31);
  const auto a=secretVariant(base,mask,41),b=secretVariant(base,mask,42);
  auto edit=[&](const QImage& source){
   EditDocument doc(source);if(redactFirst)doc.add(box(Shape::Kind::Redact,mask));
   // A pixelation and a blur straddling the mask read only redacted pixels.
   auto pixelate=box(Shape::Kind::Blur,mask.adjusted(-13,-7,17,9));pixelate.pixelate=true;pixelate.strength=9;doc.add(pixelate);
   auto mosaic=box(Shape::Kind::Blur,QRect(mask.right()+1,mask.top(),20,mask.height()));mosaic.pixelate=true;mosaic.strength=64;doc.add(mosaic);
   Shape step;step.kind=Shape::Kind::Step;step.rect=QRect(mask.left()+4,mask.top()-6,36,36);step.number=12;doc.add(step);
   Shape pen;pen.kind=Shape::Kind::Pen;pen.width=6;pen.points={{30,40},{55,36},{80,52},{120,44}};doc.add(pen);
   doc.add(box(Shape::Kind::Ellipse,mask.adjusted(-6,-6,6,6)));
   Shape line;line.kind=Shape::Kind::Line;line.from={10,10};line.to=mask.center();line.width=8;doc.add(line);
   if(!redactFirst)doc.add(box(Shape::Kind::Redact,mask));
   if(cropped)doc.setCrop(QRect(45,20,120,80));
   return doc;
  };
  const auto first=edit(a),second=edit(b);
  QCOMPARE(first.render(),second.render());
  const auto png=first.exportPng();QVERIFY(!png.isEmpty());QCOMPARE(png,second.exportPng());QVERIFY(!inspectSanitizedPng(png));
 }
 // #1893: with no style the export is what it always was; with one, the capture's pixels are copied exactly
 // inside the rounded outline, and a transparent backdrop keeps no hidden colour.
 void captureStyleWrapsTheExportWithoutChangingIt(){
  const auto base=noise({240,160},21);
  EditDocument plain(base),styled(base);
  QCOMPARE(styled.exportPng(),plain.exportPng());
  auto look=CaptureStyle::preset("graphite");
  QVERIFY(styled.setCaptureStyle(look));QVERIFY(styled.modified());
  const auto image=styled.render();const auto geometry=look.geometry(base.size());
  QCOMPARE(image.size(),geometry.canvas);QCOMPARE(styled.exportSize(),geometry.canvas);
  for(int y=geometry.radius;y<base.height()-geometry.radius;++y)for(int x=geometry.radius;x<base.width()-geometry.radius;++x)
   if(image.pixel(x+geometry.padding,y+geometry.padding)!=base.pixel(x,y))QFAIL(qPrintable(QString("pixel %1,%2 changed").arg(x).arg(y)));
  QVERIFY(!inspectSanitizedPng(styled.exportPng()));
  // Undo takes the style off again, back to the plain export.
  QVERIFY(styled.undo());QCOMPARE(styled.exportPng(),plain.exportPng());
  // The shadow runs along the whole bottom edge, not only under the corners.
  {EditDocument paper(base);QVERIFY(paper.setCaptureStyle(CaptureStyle::preset("paper")));const auto shown=paper.render();const auto at=CaptureStyle::preset("paper").geometry(base.size());
   const int below=at.padding+base.height()+int(at.offsetY)+1;
   QVERIFY2(qGray(shown.pixel(shown.width()/2,below))<qGray(QColor("#efeee9").rgb())-8,"no shadow under the middle of the bottom edge");}
  // #3030: with every padding, corners on or off and for a capture lower than the blur, the shadow is as dark as a
  // blur of the whole rectangle: black at 96 of 255 times the normal curve, and gone at the canvas edge.
  for(const auto& size:{QSize(1200,800),QSize(700,28)})for(const auto& padding:{"small","medium","large"})for(const bool corners:{true,false}) {
   auto white=CaptureStyle::preset("paper");white.backdrop="color";white.color="#ffffff";white.padding=padding;white.corners=corners;
   const auto at=white.geometry(size);QImage capture(size,QImage::Format_RGB32);capture.fill(Qt::white);
   const auto shown=putgd::style::render(capture,white,at,{});QCOMPARE(shown.size(),at.canvas);
   // The width of three box passes, a little more than sigma.
   const double box=std::max(1L,std::lround(at.sigma)),width=std::sqrt(box*(box+1));
   const auto curve=[&](double z){return .5*(1+std::erf(z/width/std::sqrt(2.)));};
   for(const int below:{0,at.padding/4,at.padding/2}) {
    const double inside=at.offsetY-below-.5,expected=255-96*(curve(inside)-curve(inside-size.height()));
    const int seen=qGray(shown.pixel(at.canvas.width()/2,at.padding+size.height()+below));
    QVERIFY2(std::abs(seen-expected)<=4,qPrintable(QString("%1x%2 %3 corners %4, %5 below: %6, expected %7").arg(size.width()).arg(size.height()).arg(padding).arg(corners).arg(below).arg(seen).arg(expected)));
   }
   QCOMPARE(qGray(shown.pixel(at.canvas.width()/2,at.canvas.height()-1)),255);
  }
  // Clear: transparent around the capture, with no colour hidden under alpha 0.
  EditDocument clear(base);QVERIFY(clear.setCaptureStyle(CaptureStyle::preset("clear")));
  const auto transparent=clear.render();QVERIFY(transparent.hasAlphaChannel());
  QCOMPARE(qAlpha(transparent.pixel(0,0)),0);QCOMPARE(transparent.pixel(0,0),QRgb(0));
  // #3751: on a transparent PNG, the shadow falls only outside the capture outline so
  // transparent interior pixels stay transparent on Clear and show clean backdrop on Paper.
  QImage transparentSource(240,160,QImage::Format_ARGB32);transparentSource.fill(Qt::transparent);
  for(int y=40;y<120;++y)for(int x=60;x<180;++x)transparentSource.setPixel(x,y,qRgba(20,160,220,255));
  for(const bool corners:{true,false}){
   auto clearStyle=CaptureStyle::preset("clear");clearStyle.corners=corners;
   EditDocument clearAlpha(transparentSource);QVERIFY(clearAlpha.setCaptureStyle(clearStyle));
   const auto at=clearStyle.geometry(transparentSource.size());
   const auto rendered=clearAlpha.render();QVERIFY(rendered.hasAlphaChannel());
   // Transparent interior pixels inside the capture bounds must remain fully transparent.
   const QRgb interior=rendered.pixel(at.padding+20,at.padding+80);
   QVERIFY2(qAlpha(interior)==0&&interior==QRgb(0),qPrintable(QString("corners=%1 clear interior got rgba(%2,%3,%4,%5)").arg(corners).arg(qRed(interior)).arg(qGreen(interior)).arg(qBlue(interior)).arg(qAlpha(interior))));
   // Opaque capture content inside the outline is unchanged.
   QCOMPARE(rendered.pixel(at.padding+120,at.padding+80),qRgba(20,160,220,255));
   // Drop shadow outside the bottom edge of the capture frame is still drawn.
   const int below=at.padding+transparentSource.height()+int(at.offsetY)+1;
   QVERIFY2(qAlpha(rendered.pixel(rendered.width()/2,below))>=20,"clear preset lost outside drop shadow");
   // Editor canvas calls style::paintBackdrop directly over the canvas well: interior stays well color.
   QImage canvasWell(at.canvas,QImage::Format_RGB32);canvasWell.fill(QColor(30,32,36));
   {QPainter p(&canvasWell);putgd::style::paintBackdrop(p,clearStyle,at,transparentSource.size(),{});}
   QCOMPARE(QColor(canvasWell.pixel(at.padding+20,at.padding+80)),QColor(30,32,36));
   QVERIFY(qGray(canvasWell.pixel(at.canvas.width()/2,below))<qGray(QColor(30,32,36).rgb()));
  }
  {
   EditDocument paperAlpha(transparentSource);QVERIFY(paperAlpha.setCaptureStyle(CaptureStyle::preset("paper")));
   const auto at=CaptureStyle::preset("paper").geometry(transparentSource.size());
   const auto rendered=paperAlpha.render();
   // Transparent interior pixels on Paper show pure Paper backdrop, not darkened by the shadow box.
   QCOMPARE(QColor(rendered.pixel(at.padding+20,at.padding+80)),QColor("#efeee9"));
   // Picture backdrop also restores exact unshadowed backdrop pixels inside transparent areas.
   CaptureStyle picStyle=CaptureStyle::preset("paper");picStyle.backdrop="picture";
   QImage bgPic(120,80,QImage::Format_RGB32);bgPic.fill(QColor(40,140,200));
   const auto picRendered=putgd::style::render(transparentSource,picStyle,at,bgPic);
   QCOMPARE(QColor(picRendered.pixel(at.padding+20,at.padding+80)),QColor(40,140,200));
  }
  // #3751 S1: rounded bottom corners must never get an aliased jagged rim.
  // Opaque captures (RGB32 and fully-opaque ARGB32) stay byte-identical to an unclipped shadow.
  for(const auto format:{QImage::Format_RGB32,QImage::Format_ARGB32}){
   QImage darkOpaque(400,300,format);darkOpaque.fill(qRgba(32,32,32,255));
   const auto paper=CaptureStyle::preset("paper");const auto at=paper.geometry(darkOpaque.size());
   const auto rendered=putgd::style::render(darkOpaque,paper,at,{});
   QImage ref(at.canvas,QImage::Format_RGB32);ref.fill(Qt::black);
   {
    QPainter p(&ref);
    putgd::style::paintBackdrop(p,paper,at,darkOpaque.size(),{},false);
    QBrush texture(darkOpaque);texture.setTransform(QTransform::fromTranslate(at.padding,at.padding));
    p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);p.setBrush(texture);
    p.drawPath(putgd::style::captureOutline(at,darkOpaque.size()));
   }
   for(int y=at.padding+darkOpaque.height()-at.radius-2;y<=at.padding+darkOpaque.height()+2;++y)
    for(int x=at.padding-2;x<=at.padding+at.radius+2;++x)
     QCOMPARE(rendered.pixel(x,y),ref.pixel(x,y));
  }
  {
   // Transparent ARGB32 capture with opaque dark corners: both Paper (antialiased backdrop restore)
   // and Clear (antialiased DestinationOut) keep the bottom-left corner arc smooth without jagged
   // stair-step alternation while still keeping the transparent center clean.
   QImage darkWithHole(400,300,QImage::Format_ARGB32);darkWithHole.fill(qRgba(32,32,32,255));
   for(int y=100;y<200;++y)for(int x=120;x<280;++x)darkWithHole.setPixel(x,y,qRgba(0,0,0,0));
   const auto clearStyle=CaptureStyle::preset("clear");const auto atClear=clearStyle.geometry(darkWithHole.size());
   const auto clearOut=putgd::style::render(darkWithHole,clearStyle,atClear,{});
   QCOMPARE(clearOut.pixel(atClear.padding+200,atClear.padding+150),QRgb(0));
   for(int dy=0;dy<atClear.radius;++dy){
    const int y=atClear.padding+darkWithHole.height()-1-dy;
    int prev=255;
    for(int x=atClear.padding+atClear.radius;x>=atClear.padding-2;--x){
     const int a=qAlpha(clearOut.pixel(x,y));
     QVERIFY2(a<=prev+2,qPrintable(QString("Clear non-monotonic corner alpha at (%1,%2): %3 after %4").arg(x).arg(y).arg(a).arg(prev)));
     prev=a;
    }
   }
   const auto paperStyle=CaptureStyle::preset("paper");const auto atPaper=paperStyle.geometry(darkWithHole.size());
   const auto paperOut=putgd::style::render(darkWithHole,paperStyle,atPaper,{});
   QCOMPARE(QColor(paperOut.pixel(atPaper.padding+200,atPaper.padding+150)),QColor("#efeee9"));
   for(int dy=0;dy<atPaper.radius;++dy){
    const int y=atPaper.padding+darkWithHole.height()-1-dy;
    int prev=0;
    for(int x=atPaper.padding+atPaper.radius;x>=atPaper.padding-2;--x){
     const int g=qGray(paperOut.pixel(x,y));
     QVERIFY2(g+2>=prev,qPrintable(QString("Paper non-monotonic corner luma at (%1,%2): %3 after %4").arg(x).arg(y).arg(g).arg(prev)));
     prev=g;
    }
   }
  }
  // The agent command: a preset turns it on, a field changes one part, enabled false turns it off; one undo step each.
  EditDocument agent(base);QJsonArray created;QString code,message;
  QVERIFY2(Commands::apply(agent,{QJsonObject{{"op","style"},{"preset","amber"}}},created,code,message),qPrintable(message));
  QCOMPARE(Commands::state(agent)["style"].toObject()["preset"].toString(),QString("amber"));
  QVERIFY2(Commands::apply(agent,{QJsonObject{{"op","style"},{"padding","large"}}},created,code,message),qPrintable(message));
  QCOMPARE(agent.captureStyle().padding,QString("large"));QCOMPARE(Commands::state(agent)["style"].toObject()["preset"].toString(),QString("custom"));
  QVERIFY(!Commands::apply(agent,{QJsonObject{{"op","style"}}},created,code,message));QCOMPARE(code,QString("edit_command_invalid"));
  QVERIFY(!Commands::apply(agent,{QJsonObject{{"op","style"},{"backdrop",QJsonObject{{"kind","picture"}}}}},created,code,message));
  QVERIFY(Commands::apply(agent,{QJsonObject{{"op","style"},{"enabled",false}}},created,code,message));
  QCOMPARE(agent.exportPng(),plain.exportPng());
 }
 // #3748: emoji from color bitmap fonts draw as pictures while outline letters keep their contrast stroke and fill.
 void emojiTextDrawsColorPicturesAndKeepsOutlines(){
  // When the system has a color emoji font, textFont() puts it right behind the primary family.
  // Probe before adding the temporary test font so this checks the real system Fontconfig match.
  const QFont emojiProbe(QStringLiteral("emoji"));
  const auto emojiFamily=QFontInfo(emojiProbe).family();
  const auto emojiRaw=QRawFont::fromFont(emojiProbe);
  const bool systemEmojiIsPicture=!emojiFamily.isEmpty()&&emojiRaw.isValid()&&
   (!emojiRaw.fontTable("CBLC").isEmpty()||!emojiRaw.fontTable("CPAL").isEmpty()||!emojiRaw.fontTable("sbix").isEmpty()||!emojiRaw.fontTable("SVG ").isEmpty());
  if(systemEmojiIsPicture){
   const auto defaultFamilies=textFont({},36).families();
   QVERIFY2(defaultFamilies.contains(emojiFamily),qPrintable(QString("emoji=%1 got=%2").arg(emojiFamily,defaultFamilies.join(","))));
   const auto customFamilies=textFont(QStringLiteral("DejaVu Sans"),36).families();
   QVERIFY2(customFamilies.size()>=2&&customFamilies.first()==QStringLiteral("DejaVu Sans")&&customFamilies.contains(emojiFamily),qPrintable(QString("emoji=%1 got=%2").arg(emojiFamily,customFamilies.join(","))));
  }
  const QString family=QStringLiteral("PutgdTestEmoji3748");
  const int fontId=QFontDatabase::addApplicationFontFromData(makeTestColorEmojiFont(family));
  QVERIFY2(fontId>=0,"failed to load synthetic CBDT/CBLC test font");
  const auto cleanup=qScopeGuard([fontId]{QFontDatabase::removeApplicationFont(fontId);});
  QImage base(420,120,QImage::Format_RGB32);base.fill(QColor(40,44,52));
  EditDocument doc(base);
  Shape mixed;mixed.kind=Shape::Kind::Text;mixed.fontFamily=family;mixed.fontPixels=36;mixed.color=QColor(220,38,38);
  mixed.text=QString::fromUtf8("Äöü \xF0\x9F\x9A\x80 \xF0\x9F\x8E\x89");mixed.rect=QRect(16,24,360,50);
  doc.add(mixed);
  const auto rendered=doc.render();
  int redOutline=0,whiteStroke=0,tealCount=0,limeCount=0,redMaxX=-1,tealMinX=9999,tealMaxX=-1,limeMinX=9999;
  for(int y=0;y<rendered.height();++y){
   for(int x=0;x<rendered.width();++x){
    const auto p=rendered.pixel(x,y);const int r=qRed(p),g=qGreen(p),b=qBlue(p);
    if(r>180&&g<70&&b<70){++redOutline;redMaxX=std::max(redMaxX,x);}
    if(r>220&&g>220&&b>220)++whiteStroke;
    if(b>150&&g>140&&r<60){++tealCount;tealMinX=std::min(tealMinX,x);tealMaxX=std::max(tealMaxX,x);}
    if(g>150&&r<80&&b<120){++limeCount;limeMinX=std::min(limeMinX,x);}
   }
  }
  QVERIFY2(redOutline>80&&whiteStroke>80,qPrintable(QString("outline letters lost: red=%1 white=%2").arg(redOutline).arg(whiteStroke)));
  QVERIFY2(tealCount>40,qPrintable(QString("first color emoji missing: teal=%1").arg(tealCount)));
  QVERIFY2(limeCount>40,qPrintable(QString("second color emoji missing: lime=%1").arg(limeCount)));
  QVERIFY2(tealMinX>redMaxX&&limeMinX>tealMaxX,qPrintable(QString("ordering wrong: redMax=%1 teal=[%2,%3] limeMin=%4").arg(redMaxX).arg(tealMinX).arg(tealMaxX).arg(limeMinX)));
  // Emoji-only label has non-empty output bounds covering the rendered picture.
  Shape onlyEmoji=mixed;onlyEmoji.text=QString::fromUtf8("\xF0\x9F\x9A\x80");
  const auto bounds=textOutputBounds(onlyEmoji);
  QVERIFY2(!bounds.isEmpty()&&bounds.width()>=12&&bounds.height()>=12,qPrintable(QString("bounds=%1,%2 %3x%4").arg(bounds.x()).arg(bounds.y()).arg(bounds.width()).arg(bounds.height())));
  // Repeating render with a different string (bypassing textGraphic's cache) after
  // textOutputBounds() must not corrupt FreeType bitmap advances or squish emoji.
  Shape reversed=mixed;reversed.text=QString::fromUtf8("\xF0\x9F\x8E\x89 \xF0\x9F\x9A\x80 Äöü");
  EditDocument second(base);second.add(reversed);
  const auto again=second.render();
  int revLimeMaxX=-1,revTealMinX=9999;
  for(int y=0;y<again.height();++y){
   for(int x=0;x<again.width();++x){
    const auto p=again.pixel(x,y);const int r=qRed(p),g=qGreen(p),b=qBlue(p);
    if(g>150&&r<80&&b<120)revLimeMaxX=std::max(revLimeMaxX,x);
    if(b>150&&g>140&&r<60)revTealMinX=std::min(revTealMinX,x);
   }
  }
  QVERIFY2(revLimeMaxX>=0&&revTealMinX>revLimeMaxX,qPrintable(QString("advances corrupted on fresh layout: limeMax=%1 tealMin=%2").arg(revLimeMaxX).arg(revTealMinX)));
  // Worker-thread export via snapshotForExport() must match the GUI render byte-for-byte.
  const auto snapshot=doc.snapshotForExport();QImage workerOut;
  std::thread worker([&]{workerOut=snapshot.render();});worker.join();
  QCOMPARE(workerOut,rendered);
  // Pure outline text produces no picture bitmap and keeps its vector outline + contrast stroke look.
  Shape plain;plain.kind=Shape::Kind::Text;plain.fontPixels=36;plain.color=QColor(220,38,38);
  plain.text=QString::fromUtf8("ÄÖÜäöüß 123");plain.rect=QRect(16,24,360,50);
  const auto plainGraphic=textGraphic(plain);
  QVERIFY(!plainGraphic.outline.isEmpty());
  QVERIFY(plainGraphic.picture.isNull());
  // Legacy QPainterPath* overload (used by recording preview/export) keeps null and frozen paths identical,
  // even on a label containing emoji.
  for(const Shape& sample:{plain,mixed}){
   QImage legacyNull(420,120,QImage::Format_RGB32);legacyNull.fill(QColor(40,44,52));
   QImage legacyFrozen=legacyNull;
   {QPainter p(&legacyNull);EditDocument::paintAnnotation(p,sample,static_cast<const QPainterPath*>(nullptr));}
   {const auto path=textPath(sample);QPainter p(&legacyFrozen);EditDocument::paintAnnotation(p,sample,&path);}
   QCOMPARE(legacyNull,legacyFrozen);
  }
 }
};
QTEST_MAIN(EditorTest)
#include "test_editor.moc"
