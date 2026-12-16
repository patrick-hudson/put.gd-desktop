#pragma once
#include <QJsonObject>
#include <QString>
#include <QStringList>
namespace putgd {
struct OperationItem;
// #2180: how a copied link is written. "link" is the bare URL (the default and
// every older configuration), "markdown" `![name](url)` or `[name](url)`, "html"
// `<img src alt>` or `<a href>`.
namespace linkformat {
const QStringList& names();
bool valid(const QString& format);
// Whether a browser opening this link shows the picture itself, so the image
// form fits: an image type browsers draw, from a destination whose link serves
// the file's own bytes. Encrypted links open put.gd's decrypting page, Proton
// Drive and Nextcloud links open a share page, a WebDAV link counts only when it
// is not the file's own WebDAV address (`davTarget`, the receipt's
// objectReference.target): without a Link address it asks for the sign-in. A
// custom uploader's link counts only when its path names an image file.
bool showsImage(const QString& mime, const QString& providerId, const QString& url, bool encrypted, const QString& davTarget = {});
bool showsImage(const OperationItem& item);
// The item's link written in the format; empty when it has no link. An encrypted
// link is labelled "Encrypted file": its file name is kept from the destination
// (docs/design/encrypted-links.md), so the pasted text doesn't reveal it either.
QString text(const OperationItem& item, const QString& format);
// The same for a History record (HistoryStore::detail: its link, name, mime, encrypted and receipt).
QString recordText(const QJsonObject& record, const QString& format);
// The same from parts.
QString text(const QString& url, const QString& label, bool image, const QString& format);
}
}
