#include "HistoryDrag.h"
#include "putgd/strings/history.h"
#include "RoundedBox.h"
#include "Theme.h"
#include "Ui.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QPainter>
#include <QTimer>
#include <fcntl.h>
#include <unistd.h>
namespace putgd::historydrag {
namespace {
QJsonArray files(const QJsonObject& row){auto list=row["records"].toArray();if(list.isEmpty()&&!row.contains("operation"))list.append(row);return list;}
// #2179: a page drags its link only, never a file. Its private bundle is not the page, and a page
// keeps no local copy; even a record that claimed one would not go as a file.
bool isPage(const QJsonObject& file){return file["mime"].toString()==QLatin1String("application/vnd.putgd.page")||file["page"].isObject();}
QString localPath(const QJsonObject& file){if(isPage(file))return {};const auto local=file["local"].toObject();const auto path=local["path"].toString();return local["status"]=="saved"&&QFileInfo(path).isAbsolute()?path:QString{};}
QUrl liveLink(const QJsonObject& file){
 if(!file["linkAvailable"].toBool())return {};
 // History may have been open since the link expired; an expired link is not offered (Copy link refreshes it).
 const auto expires=QDateTime::fromString(file["linkExpiresAt"].toString(),Qt::ISODateWithMs);if(expires.isValid()&&expires<=QDateTime::currentDateTimeUtc())return {};
 const QUrl url(file["link"].toString(),QUrl::StrictMode);
 return url.isValid()&&(url.scheme()=="https"||url.scheme()=="http")&&!url.host().isEmpty()?url:QUrl{};
}
bool defaultExists(const QString& path){return QFileInfo(path).isFile();}
QByteArray uriListBytes(const QList<QUrl>& urls){QByteArray out;for(const auto& url:urls)out+=url.toEncoded()+"\r\n";return out;}
QByteArray plainBytes(const QList<QUrl>& urls){QStringList lines;for(const auto& url:urls)lines.append(url.toString(QUrl::FullyEncoded));return lines.join('\n').toUtf8();}
constexpr auto documentsService="org.freedesktop.portal.Documents";
void stopTransfer(const QString& key){
 auto message=QDBusMessage::createMethodCall(documentsService,"/org/freedesktop/portal/documents","org.freedesktop.portal.FileTransfer","StopTransfer");
 message<<key;QDBusConnection::sessionBus().call(message,QDBus::NoBlock);
}
// Hands the files to the file-transfer portal and answers its key, or nothing when
// the portal refuses: the drop target then reads text/uri-list instead.
QByteArray portalKey(const QList<QUrl>& urls){
 static const int registered=[]{qDBusRegisterMetaType<QList<QDBusUnixFileDescriptor>>();return 0;}();Q_UNUSED(registered);
 auto bus=QDBusConnection::sessionBus();if(!bus.isConnected())return {};
 auto start=QDBusMessage::createMethodCall(documentsService,"/org/freedesktop/portal/documents","org.freedesktop.portal.FileTransfer","StartTransfer");
 // Read-only for the target. Not ended by its first retrieval: Nautilus retrieves once to
 // preview the drop and again on it. The drag ends it (DragData).
 start<<QVariantMap{{"writable",false},{"autostop",false}};
 // A local service that answers in milliseconds; a portal that stalls costs at most a second per
 // call, and the target then reads text/uri-list instead.
 const QDBusReply<QString> key=bus.call(start,QDBus::Block,1000);if(!key.isValid()||key.value().isEmpty())return {};
 const auto stop=[&]{stopTransfer(key.value());return QByteArray{};};
 // Session buses commonly take at most 16 descriptors a message, so the files go in batches.
 for(qsizetype first=0;first<urls.size();first+=16){
  QList<QDBusUnixFileDescriptor> fds;
  for(const auto& url:urls.mid(first,16)){const int fd=::open(QFile::encodeName(url.toLocalFile()).constData(),O_PATH|O_CLOEXEC);if(fd<0)return stop();fds.append(QDBusUnixFileDescriptor(fd));::close(fd);}
  auto add=QDBusMessage::createMethodCall(documentsService,"/org/freedesktop/portal/documents","org.freedesktop.portal.FileTransfer","AddFiles");
  add<<key.value()<<QVariant::fromValue(fds)<<QVariantMap{};
  if(bus.call(add,QDBus::Block,1000).type()!=QDBusMessage::ReplyMessage)return stop();
 }
 // NUL-terminated, as GTK writes it.
 return key.value().toUtf8()+'\0';
}
class DragData final:public QMimeData {
public:
 DragData(Payload payload,bool portal):payload_(std::move(payload)),formats_(historydrag::formats(payload_,portal)){}
 // The drag's one transfer ends when the drag lets go of its data, a little later so a target
 // still retrieving the files finishes first.
 ~DragData()override{if(key_.size()>1)QTimer::singleShot(10000,[key=QString::fromUtf8(key_.chopped(1))]{stopTransfer(key);});}
 QStringList formats()const override{return formats_;}
 bool hasFormat(const QString& mime)const override{return formats_.contains(mime);}
protected:
 QVariant retrieveData(const QString& mime,QMetaType type)const override{
  if(!formats_.contains(mime))return {};
  // urls() asks for a list of URLs; the platform drag code asks for bytes.
  if(mime==uriList&&type.id()==QMetaType::QVariantList){QVariantList list;for(const auto& url:payload_.urls)list.append(url);return list;}
  if(mime==uriList)return uriListBytes(payload_.urls);
  if(mime==plainText)return plainBytes(payload_.urls);
  // One transfer for the whole drag, made when a target first asks; a portal that failed or
  // stalled once is not asked again during this drag.
  if(mime==portalTransfer){if(!portalAsked_){portalAsked_=true;key_=portalKey(payload_.urls);}return key_;}
  return {};
 }
private:
 Payload payload_;QStringList formats_;mutable bool portalAsked_=false;mutable QByteArray key_;
};
}
bool draggable(const QJsonObject& row){for(const auto& value:files(row)){const auto file=value.toObject();const auto path=localPath(file);if((!path.isEmpty()&&defaultExists(path))||liveLink(file).isValid())return true;}return false;}
Payload build(const QList<QJsonObject>& rows,const std::function<bool(const QString&)>& fileExists){
 Payload payload;if(rows.isEmpty()){payload.reason="no_rows";return payload;}
 const auto exists=fileExists?fileExists:defaultExists;
 struct Offer {QString id,name,mime,category,path;QUrl link;};
 QList<Offer> offers;int total=0;
 for(const auto& row:rows)for(const auto& value:files(row)){const auto file=value.toObject();++total;Offer offer{file["id"].toString(),file["name"].toString(),file["mime"].toString(),file["category"].toString(),localPath(file),liveLink(file)};if(!offer.path.isEmpty()&&!exists(offer.path))offer.path.clear();offers.append(offer);}
 // The pressed row's first file that offers anything decides the kind.
 const int pressedFiles=int(files(rows.first()).size());
 for(int i=0;i<pressedFiles&&payload.kind==Payload::Kind::None;++i){if(!offers[i].path.isEmpty())payload.kind=Payload::Kind::Files;else if(offers[i].link.isValid())payload.kind=Payload::Kind::Links;}
 if(payload.kind==Payload::Kind::None){payload.reason="nothing_to_drag";for(const auto& offer:std::as_const(offers))++(!offer.path.isEmpty()?payload.leftOutLocalCopy:offer.link.isValid()?payload.leftOutLinkOnly:payload.leftOutNothing);payload.leftOut=total;return payload;}
 const bool asFiles=payload.kind==Payload::Kind::Files;
 for(const auto& offer:std::as_const(offers)){
  // A file goes as its link only when it has no local copy: a links drag leaves local copies out.
  if(asFiles?offer.path.isEmpty():(!offer.link.isValid()||!offer.path.isEmpty())){++(!offer.path.isEmpty()?payload.leftOutLocalCopy:offer.link.isValid()?payload.leftOutLinkOnly:payload.leftOutNothing);continue;}
  const auto url=asFiles?QUrl::fromLocalFile(offer.path):offer.link;if(payload.urls.contains(url))continue;
  if(payload.urls.isEmpty())payload.category=offer.category;
  payload.urls.append(url);payload.names.append(offer.name);payload.ids.append(offer.id);
 }
 payload.pressedThumbnail=!offers.isEmpty()&&payload.ids.contains(offers.first().id);
 payload.leftOut=payload.leftOutLocalCopy+payload.leftOutLinkOnly+payload.leftOutNothing;
 return payload;
}
bool portalAvailable(){
 auto bus=QDBusConnection::sessionBus();if(!bus.isConnected()||!bus.interface())return false;
 if(bus.interface()->isServiceRegistered(documentsService))return true;
 // D-Bus starts the document portal on first use; it need not be running yet.
 static const bool activatable=[bus]{const QDBusReply<QStringList> names=bus.interface()->activatableServiceNames();return names.isValid()&&names.value().contains(documentsService);}();
 return activatable;
}
QStringList formats(const Payload& payload,bool portal){
 if(payload.kind==Payload::Kind::Links)return {uriList,plainText};
 if(payload.kind!=Payload::Kind::Files)return {};
 // Chromium, Electron and X11 targets read text/uri-list and take the first format they
 // know, so it leads. No image bytes: Nautilus takes an image over a file list and saves
 // it re-encoded as "Dropped Image.png", not the original file under its own name.
 QStringList list{uriList};if(portal)list.append(portalTransfer);return list;
}
QMimeData* mimeData(const Payload& payload,bool portal){return new DragData(payload,portal);}
QJsonObject describe(const Payload& payload,bool portal){
 QJsonArray formatList;
 for(const auto& mime:formats(payload,portal)){
  QJsonObject entry{{"mime",mime}};
  if(mime==uriList)entry["text"]=QString::fromUtf8(uriListBytes(payload.urls));
  else if(mime==plainText)entry["text"]=QString::fromUtf8(plainBytes(payload.urls));
  else if(mime==portalTransfer)entry["onDrop"]=true;  // the key is made only when a target asks
  formatList.append(entry);
 }
 QJsonArray urls;for(const auto& url:payload.urls)urls.append(url.toString(QUrl::FullyEncoded));
 return {{"kind",payload.kind==Payload::Kind::Files?"files":payload.kind==Payload::Kind::Links?"links":"none"},{"reason",payload.reason},{"formats",formatList},{"urls",urls},
  {"names",QJsonArray::fromStringList(payload.names)},{"ids",QJsonArray::fromStringList(payload.ids)},{"leftOut",payload.leftOut},{"leftOutReasons",QJsonObject{{"localCopy",payload.leftOutLocalCopy},{"linkOnly",payload.leftOutLinkOnly},{"nothing",payload.leftOutNothing}}},{"actions",QJsonArray{"copy"}},{"portal",portal}};
}
QPoint pixmapHotSpot(){return QPoint(Ui::scaled(4),Ui::scaled(4));}
QString leftOutNotice(const Payload& p){
 if(!p.leftOut)return {};
 // Short sentences (docs/design/voice.md): how many and from which drag, then each reason. No advice:
 // a file inside a grouped row comes back with the same row, so "drag it on its own" may not be true.
 
 const int reasons=(p.leftOutLocalCopy>0)+(p.leftOutLinkOnly>0)+(p.leftOutNothing>0);const bool one=p.leftOut==1;
 // One reason: "It has"/"They have" for every file left out; several: each with its count.
 using Plain=QString(*)();using Counted=QString(*)(qint64);
 const auto reason=[&](int n,Plain it,Plain they,Counted counted){return reasons==1?(one?it():they()):counted(n);};
 QStringList sentences{p.kind==Payload::Kind::Links?strings::history::drag::left_out_links(p.leftOut):strings::history::drag::left_out_files(p.leftOut)};
 if(p.leftOutLocalCopy)sentences.append(reason(p.leftOutLocalCopy,[](){return strings::history::drag::it_local_copy();},[](){return strings::history::drag::they_local_copy();},[](qint64 count){return strings::history::drag::count_local_copy(count);}));
 if(p.leftOutLinkOnly)sentences.append(reason(p.leftOutLinkOnly,[](){return strings::history::drag::it_link_only();},[](){return strings::history::drag::they_link_only();},[](qint64 count){return strings::history::drag::count_link_only(count);}));
 if(p.leftOutNothing)sentences.append(reason(p.leftOutNothing,[](){return strings::history::drag::it_nothing();},[](){return strings::history::drag::they_nothing();},[](qint64 count){return strings::history::drag::count_nothing(count);}));
 return sentences.join(' ');
}
QPixmap pixmap(const Payload& payload,const QImage& thumbnail,qreal dpr){
 const auto& t=Theme::current();const int count=int(payload.urls.size());
 const int pad=Ui::space(Ui::Space::s),badge=Ui::scaled(22),radius=Ui::Metric::radius;
 // A clear margin at the top left holds the pointer (pixmapHotSpot), so it covers neither glyph nor
 // name (XCURSOR_SIZE is in device pixels on X11, logical on Wayland compositors),
 // name, and the badge's room is always kept, so the pointer sits the same way with or without one.
 const int lead=qMax(Ui::scaled(14),qRound(qEnvironmentVariableIntValue("XCURSOR_SIZE")/(QGuiApplication::platformName()==QLatin1String("xcb")?qMax<qreal>(1.0,dpr):1.0)*2/3)),over=badge/2;
 QSizeF body;QImage picture;
 if(!thumbnail.isNull()&&payload.kind==Payload::Kind::Files&&payload.pressedThumbnail){
  // At most 128 logical pixels whatever the text size, and never a sliver: a tall scrolling
  // capture or a thin strip is cropped around its centre to at least 48.
  const int edge=qRound(128*dpr),least=qRound(48*dpr);
  QSize size=thumbnail.size().scaled(edge,edge,Qt::KeepAspectRatio);size=QSize(qBound(least,size.width(),edge),qBound(least,size.height(),edge));
  const auto filled=thumbnail.scaled(size,Qt::KeepAspectRatioByExpanding,Qt::SmoothTransformation);
  picture=filled.copy(QRect(QPoint((filled.width()-size.width())/2,(filled.height()-size.height())/2),size));body=QSizeF(picture.size())/dpr;
 }
 const QFont font=Ui::font(Ui::Type::body);const QFontMetricsF metrics(font);const int iconSize=Ui::scaled(16),textWidth=Ui::scaled(240);
 const int cardHeight=qMax(Ui::scaled(36),qCeil(metrics.height())+2*pad);
 // The badge, measured first: on a card the text keeps clear of it at any count and text size.
 const QString number=count>99?QString("99+"):QString::number(count);const QFont strong=Ui::font(Ui::Type::metadata,true);
 const int pillWidth=count>1?qMax(badge,qCeil(QFontMetricsF(strong).horizontalAdvance(number))+Ui::scaled(10)):0;
 const int rightPad=count>1&&picture.isNull()?qMax(pad,pillWidth-over+Ui::space(Ui::Space::xs)):pad;
 // The card names the pressed item; the badge alone carries the count. A link shows itself, without
 // its scheme, query or fragment (an encrypted link's key never shows), keeping its host whole and
 // shortening only its path; a host too long for the card is cut at its end. The text is shortened
 // first and the card sized to it.
 const bool links=payload.kind==Payload::Kind::Links;const auto first=payload.urls.value(0);
 const QString name=links?first.toDisplayString(QUrl::RemoveScheme|QUrl::RemoveUserInfo|QUrl::RemoveQuery|QUrl::RemoveFragment).mid(2):payload.names.value(0);
 QString shown=metrics.elidedText(name,QFileInfo(name).suffix().isEmpty()?Qt::ElideRight:Qt::ElideMiddle,textWidth);
 if(links&&metrics.horizontalAdvance(name)>textWidth){const auto host=name.section('/',0,0)+'/';const qreal room=textWidth-metrics.horizontalAdvance(host);
  shown=room<metrics.horizontalAdvance(QStringLiteral("…/x"))?metrics.elidedText(name,Qt::ElideRight,textWidth):host+metrics.elidedText(name.mid(host.size()),Qt::ElideMiddle,room);}
 if(picture.isNull())body=QSizeF(pad+iconSize+pad+qCeil(metrics.horizontalAdvance(shown))+rightPad,cardHeight);
 const QSize size(lead+qCeil(body.width())+over+2,lead+qCeil(body.height())+over+2);
 QPixmap result(size*dpr);result.setDevicePixelRatio(dpr);result.fill(Qt::transparent);
 QPainter p(&result);p.setRenderHint(QPainter::Antialiasing);p.setRenderHint(QPainter::SmoothPixmapTransform);
 const QRectF box(lead,lead+over,body.width(),body.height());
 if(!picture.isNull()){p.save();p.setClipPath(Ui::roundedClip(&p,box,radius));p.setOpacity(0.85);p.drawImage(box,picture);p.restore();Ui::paintRoundedBox(&p,box,{},t.borderStrong,radius);}
 else{
  Ui::paintRoundedBox(&p,box,t.surfaceRaised,t.borderStrong,radius);
  // The glyph History's rows use for the same file (a link pairs with Copy link's).
  const auto& category=payload.category;
  const auto glyph=links?"copy":category=="images"?"images":category=="videos"?"record":category=="text"?"clipboard":"document";
  const QRectF icon(box.left()+pad,box.center().y()-iconSize/2.0,iconSize,iconSize);Ui::icon(glyph).paint(&p,icon.toRect());
  const qreal left=icon.right()+pad;
  Ui::paintText(p,QRectF(left,box.top(),box.right()-rightPad-left+1,box.height()),shown,t.text,font,Qt::AlignLeft|Qt::AlignVCenter,Qt::ElideNone);
 }
 if(count>1){
  // A ring of the page colour separates the badge from the picture or card under it.
  const QRectF pill(box.right()-pillWidth+over,box.top()-over,pillWidth,badge);Ui::paintRoundedBox(&p,pill,t.accent,t.bg,badge/2.0);
  Ui::paintText(p,pill,number,t.onAccent,strong,Qt::AlignCenter,Qt::ElideNone);
 }
 return result;
}
}
