#pragma once
#include "core/Error.h"
#include <QByteArray>
#include <QList>
#include <QString>
class QIODevice;
// Share as one page (#2179): a page is one "file" of the type application/vnd.putgd.page whose
// bytes are a bundle:
//  u32 BE manifest length || manifest JSON (compact UTF-8, at most 256 KiB) || each item's bytes,
//  in order, with nothing between them
//  manifest  {"v":1,"title":…,"items":[{"name":…,"type":…,"size":…,"caption":…},…]}, keys in that
//            order and no others
// The whole bundle must fit the one-page limit (pageLimit, the encrypted form's inlineLimit). A
// page goes into the encrypted container unchanged (format version 1), or into the viewer's plain
// form: base64 of u32 BE meta length || meta || bundle, the meta being the container's meta record
// with this type. Qt Core only: the resident and the UI link it to size and check pages.
namespace putgd::encrypt {
inline constexpr char pageType[]="application/vnd.putgd.page";
// The largest bundle: 64 MiB, the one-page form's limit (EncryptCrypto.h inlineLimit).
inline constexpr qint64 pageLimit=67108864LL;
inline constexpr qint64 maximumManifestBytes=262144;
inline constexpr int maximumPageItems=50;
// Lengths in UTF-16 code units, as the viewer's JavaScript counts them.
inline constexpr int maximumPageTitle=120;
inline constexpr int maximumPageItemName=200;
inline constexpr int maximumPageCaption=1000;
inline constexpr int maximumPageItemType=255;
struct PageItem {QString name,type;qint64 size=0;QString caption;};
struct PageManifest {QString title;QList<PageItem> items;};
// An item's name as a page carries it: `/`, `\` and control characters (U+0000 to U+001F, U+007F)
// replaced with `_`, cut to 200 characters (never inside a surrogate pair). Empty stays empty.
QString pageItemName(QString name);
// The meta record's name for a page: its title, or "put.gd album" without one (the name people see).
QString pageMetaName(const QString& title);
// A title as a page carries it: control characters and line breaks become spaces, cut to 120
// characters (never inside a surrogate pair).
QString pageTitle(QString title);
// Checks every manifest rule except the total size. page_damaged, with details.rule, when one breaks.
Error checkPageManifest(const PageManifest&);
// The manifest's one encoding (keys in order, compact, UTF-8). Doesn't check it.
QByteArray encodePageManifest(const PageManifest&);
// Reads a manifest: the exact keys, every rule, and the canonical encoding (what
// encodePageManifest writes), so one manifest has one byte form. page_damaged otherwise.
Error decodePageManifest(const QByteArray& json,PageManifest&);
// 4 + manifest + items: the bundle's length, the size put.gd shows for a page.
qint64 pageBundleBytes(qint64 manifestBytes,const QList<qint64>& itemSizes);
// The bundle's first bytes: the length word and the manifest.
QByteArray pageBundleHead(const QByteArray& manifest);
// Reads the head of a bundle `bundleBytes` long from `input` and checks that the item sizes fill
// the rest exactly and that it fits pageLimit. On success `input` is at the first item's bytes.
// page_damaged otherwise.
Error readPageBundleHead(QIODevice& input,qint64 bundleBytes,PageManifest&);
}
