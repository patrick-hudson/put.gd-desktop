#pragma once
#include "core/Error.h"
#include "core/EncryptedForms.h"
#include <QByteArray>
#include <QList>
#include <QString>
// The recipient viewer page (#2079, #2179). src/encrypt/viewer.html is the current viewer: its
// exact bytes are compiled in and pinned by SHA-256 (viewerSha256, checked by a test and by
// tools/encrypt/pin_viewer.py --check). Every viewer put.gd released before it is kept byte for
// byte in src/encrypt/viewers/<sha256>.html, compiled in too and listed in earlierViewerSha256,
// so links already shared, which carry their own copy, still open with putgd-cli open.
// A page is a viewer with its marker `<!--putgd-sealed-->` replaced by one data element, and
// nothing else changed:
//  inline  <script id="putgd-sealed" type="application/octet-stream" data-form="inline">
//          BASE64(container)</script>
//  split   <script id="putgd-sealed" type="application/octet-stream" data-form="split"
//          data-bin="NAME.bin"></script>, and the CSP's connect-src 'none' becomes
//          connect-src 'self' so the page can fetch NAME.bin beside it.
//  plain   <script id="putgd-sealed" type="application/octet-stream" data-form="plain">
//          BASE64(u32 BE meta length || meta || bundle)</script>: a page (PageBundle.h), not
//          encrypted. Only viewers that show pages have this form, and it shows only the page type.
// Qt Core only: the resident may build and parse pages without linking libcrypto.
namespace putgd::encrypt {
extern const char viewerSha256[];
// The released viewers before the current one, oldest first.
extern const char* const earlierViewerSha256[];
extern const int earlierViewerCount;
enum class PageForm {Inline,Split,Plain};
// The compiled-in current viewer, byte for byte.
QByteArray viewer();
// Whether the compiled-in current viewer still has the pinned hash.
bool viewerIntact();
// Whether the viewer with this pin shows pages (#2179): the current one and every earlier one
// released after pages were added. Only those have the plain form, and only with them does
// putgd-cli open read a page bundle as a page.
bool viewerShowsPages(const QByteArray& sha256);
// An earlier viewer's compiled-in bytes by its pin; empty when it isn't compiled in or its bytes
// don't hash to the pin.
QByteArray earlierViewer(const QByteArray& sha256);
// The current viewer's page around its data element.
QByteArray pagePrefix(bool split);
QByteArray pagePrefix(PageForm);
QByteArray pageSuffix();
QByteArray dataOpen(bool split,const QString& bin={});
QByteArray dataOpen(PageForm,const QString& bin={});
inline QByteArray dataClose() {return QByteArrayLiteral("</script>");}
// What uploading a file encrypted sends (#2405): its page and, in the split form, the data file
// beside it. The meta record inside is counted at its largest (EncryptCrypto.h maximumMetaBytes),
// so what EncryptJob writes for a file of `fileBytes` is never larger.
struct EncryptedSize {qint64 page=0,data=0;};
EncryptedSize encryptedSize(qint64 fileBytes,bool split);
// The current viewer's page frames, inline and split (destinationrules::EncryptedForms), with the inline limit:
// what the resident sends with upload choices so a window can size an encrypted upload too.
destinationrules::EncryptedForms encryptedForms(qint64 inlineLimit=67108864LL);
// A data file name the split page may name: 1 to 128 of [A-Za-z0-9_-], then ".bin".
bool validBinName(const QString&);
// The Test check's page (#2079): the "probe" vector of tests/fixtures/encrypt/vectors.json as an
// inline page. Its key is public (probeFragment), so it proves only how a destination serves a page.
QByteArray probePage();
QString probeFragment();
struct ParsedPage {
 PageForm form=PageForm::Inline;bool split=false;QString bin;QByteArray base64;
 // The viewer the page carries: viewerSha256 or one of earlierViewerSha256.
 QByteArray viewerSha256;
};
// Checks that `page` is exactly a pinned viewer (the current one or an earlier one) around one
// well-formed data element of a form that viewer has. encrypt_page_changed when anything else
// differs: it is not put.gd's viewer.
Error parsePage(const QByteArray& page,ParsedPage& parsed);
}
