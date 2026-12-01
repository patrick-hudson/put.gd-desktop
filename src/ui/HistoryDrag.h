#pragma once
// History drag-out (#2182): what dragging History rows onto another app carries.
// A file with a saved local copy goes as that file; a file without one goes as its
// live share link. The pressed row decides which kind the drag is, and the other
// selected rows join only when they offer the same kind, so a drop never mixes
// files and web links.
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QMimeData>
#include <QPixmap>
#include <QPoint>
#include <QStringList>
#include <QUrl>
#include <functional>
namespace putgd::historydrag {
inline constexpr auto uriList="text/uri-list";
inline constexpr auto plainText="text/plain";
// The file-transfer portal's key: how a Flatpak or Snap app reads a dragged file
// it cannot open by path (GTK and Firefox ask for it).
inline constexpr auto portalTransfer="application/vnd.portal.filetransfer";
struct Payload {
 enum class Kind {None,Files,Links};
 Kind kind=Kind::None;
 QList<QUrl> urls;QStringList names,ids;
 // Set for a drag of exactly one image file: its own MIME type, read from the file on drop.
 QString imageMime,imagePath;
 // Files of the dragged rows that offer neither a local copy nor a live link, or
 // only the other kind than the pressed row's.
 int leftOut=0;
 // Of those, by reason: a local copy (left out of a links drag), only a live link (left out of a
 // files drag), or neither.
 int leftOutLocalCopy=0,leftOutLinkOnly=0,leftOutNothing=0;
 // The first file's History category (images, videos, text, other), for its card glyph, and
 // whether the pressed row's own first file goes, so its thumbnail shows what the drop delivers.
 QString category;bool pressedThumbnail=false;
 // Why there is nothing to drag, for agents: "no_rows", "nothing_to_drag".
 QString reason;
 bool empty()const{return kind==Kind::None;}
};
// rows are History rows (capture groups), the pressed row first. fileExists
// replaces the filesystem check in tests.
Payload build(const QList<QJsonObject>& rows,const std::function<bool(const QString&)>& fileExists={});
// Whether a row offers a local copy that is still there or a live link.
bool draggable(const QJsonObject& row);
// The document portal that serves the file-transfer interface, on the session bus.
bool portalAvailable();
// The formats in the order the drag offers them.
QStringList formats(const Payload&,bool portal);
// The drag's data. Image bytes and the portal key are made only when a drop target asks.
QMimeData* mimeData(const Payload&,bool portal);
// What the drag carries, for ui.history dragPayload.
QJsonObject describe(const Payload&,bool portal);
// The picture under the pointer: the row's thumbnail, or a card with the file's
// name; a count badge when more than one file goes.
QPixmap pixmap(const Payload&,const QImage& thumbnail,qreal devicePixelRatio);
// Where the pointer sits on that picture: in its clear top-left margin, off the glyph and name.
QPoint pixmapHotSpot();
// The status line after a drop that left selected files out; empty when none were.
QString leftOutNotice(const Payload&);
}
