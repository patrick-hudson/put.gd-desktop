#include "EncryptPage.h"
#include "CompiledViewers.h"
#include "EncryptCrypto.h"
#include <QCryptographicHash>
#include <iterator>
#include "putgd/strings/encrypt.h"
namespace putgd::encrypt {
// Written by tools/encrypt/pin_viewer.py; a change to viewer.html changes it deliberately.
const char viewerSha256[]="c93c6a1d630d664fadb63e53c2c1339ef51b4d013634b289b871b7b8ad6a1aa6";
// Written by tools/encrypt/pin_viewer.py: every viewer released before the current one, oldest
// first, each kept as src/encrypt/viewers/<sha256>.html. Never remove one: links already shared
// carry it.
const char* const earlierViewerSha256[]={
 // earlier-viewers-begin
 "3f271e733ddbb3ab7921d52a7dc8256a8eb6fdbb7a61409371a4961ef6f3d042",
 "46f1817328c4adfe9eaf34d91bc8044ea792aaec95c6d548cdea96fe566c0634",
 "e50c62a89664fe9a71f4784a5340d4810826d5bf8faaa83666d3a3e67e430db6",
 // earlier-viewers-end
 nullptr};
const int earlierViewerCount=int(std::size(earlierViewerSha256))-1;
// The earlier viewers released before pages (#2179): they show single files only. Never add a viewer
// that shows pages here.
const char* const pagelessViewerSha256[]={"3f271e733ddbb3ab7921d52a7dc8256a8eb6fdbb7a61409371a4961ef6f3d042"};
namespace {
// v1 format identifiers; they keep the feature's original name so existing vectors and links stay valid. The data element's id, putgd-sealed, is one of them.
const QByteArray marker=QByteArrayLiteral("<!--putgd-sealed-->");
const QByteArray inlineCsp=QByteArrayLiteral("connect-src 'none'");
const QByteArray splitCsp=QByteArrayLiteral("connect-src 'self'");
const QByteArray splitOpen=QByteArrayLiteral("<script id=\"putgd-sealed\" type=\"application/octet-stream\" data-form=\"split\" data-bin=\"");
const QByteArray inlineOpen=QByteArrayLiteral("<script id=\"putgd-sealed\" type=\"application/octet-stream\" data-form=\"inline\">");
const QByteArray plainOpen=QByteArrayLiteral("<script id=\"putgd-sealed\" type=\"application/octet-stream\" data-form=\"plain\">");
Error changed() {return {"encrypt_page_changed",putgd::strings::encrypt::encrypt_page::page_isnt_put_gds_encrypted(),{}};}
bool base64Text(const QByteArray& text) {
 if(text.size()%4)return false;
 for(qsizetype i=0;i<text.size();++i){const char c=text[i];
  if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='+'||c=='/')continue;
  if(c=='='&&i>=text.size()-2&&(i==text.size()-1||text[text.size()-1]=='='))continue;
  return false;}
 return true;
}
QByteArray sha(const QByteArray& bytes) {return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();}
// A viewer as pages are checked against it: whole, with one marker and the inline CSP once.
bool wellFormed(const QByteArray& page) {return page.count(marker)==1&&page.count(inlineCsp)==1&&!page.contains(splitCsp);}
}
QByteArray viewer() {return QByteArray(reinterpret_cast<const char*>(encryptViewerBytes),qsizetype(encryptViewerSize));}
bool viewerIntact() {
 const auto page=viewer();
 return sha(page)==QByteArray(viewerSha256)&&wellFormed(page);
}
bool viewerShowsPages(const QByteArray& pin) {
 if(pin==QByteArray(viewerSha256))return true;
 bool listed=false;for(int i=0;i<earlierViewerCount;++i)if(pin==earlierViewerSha256[i])listed=true;
 if(!listed)return false;
 for(const char* pageless:pagelessViewerSha256)if(pin==pageless)return false;
 return true;
}
QByteArray earlierViewer(const QByteArray& pin) {
 bool listed=false;for(int i=0;i<earlierViewerCount;++i)if(pin==earlierViewerSha256[i])listed=true;
 if(!listed)return {};
 for(const auto* compiled=encryptEarlierViewers;compiled->sha256;++compiled) {
  if(pin!=compiled->sha256)continue;
  const QByteArray page(reinterpret_cast<const char*>(compiled->bytes),qsizetype(compiled->size));
  return sha(page)==pin&&wellFormed(page)?page:QByteArray();
 }
 return {};
}
QByteArray pagePrefix(PageForm form) {
 auto head=viewer();head.truncate(head.indexOf(marker));
 if(form==PageForm::Split)head.replace(inlineCsp,splitCsp);
 return head;
}
QByteArray pagePrefix(bool split) {return pagePrefix(split?PageForm::Split:PageForm::Inline);}
QByteArray pageSuffix() {const auto page=viewer();return page.mid(page.indexOf(marker)+marker.size());}
QByteArray probePage() {
 static const QByteArray container=QByteArrayLiteral("UEdEU0VBTDEBAAAAABAAAAAAAAADa1R8loijOZDLopPqh3yF/iPaaYootZrv7DwsRokmQu+87nchyoEAAAAAAJnbfqrab+ZMLDuTno2a6/GmFds8T4HIhSKB9qlyVw85lZVDKp4CAkBDDzKkU2rir3YgnrQKW6hWxG0DrGZ9Z2AaKJtAHQgAFzvzWsFAoelvXhrP7xA5LHkYoGnN5FskiRVPGe20yQB8oR92ecQiaVO+dEDa9ZBpptDdmrKuPd7g1PzqfA==");
 return pagePrefix(false)+dataOpen(false)+container+dataClose()+pageSuffix();
}
QString probeFragment() {return QStringLiteral("v1.")+QString::fromLatin1(QByteArray::fromHex("b88f6e3d577beb7ae6550951a8c4970711c41bc0f48cbc52ada4f44856b24aa9").toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));}
bool validBinName(const QString& name) {
 if(!name.endsWith(".bin"))return false;
 const auto stem=name.chopped(4);if(stem.isEmpty()||stem.size()>128)return false;
 for(const QChar c:stem)if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-'))return false;
 return true;
}
QByteArray dataOpen(PageForm form,const QString& bin) {
 switch(form) {
  case PageForm::Split:return splitOpen+bin.toLatin1()+"\">";
  case PageForm::Plain:return plainOpen;
  case PageForm::Inline:break;
 }
 return inlineOpen;
}
QByteArray dataOpen(bool split,const QString& bin) {return dataOpen(split?PageForm::Split:PageForm::Inline,bin);}
// The windows size an encrypted upload with destinationrules' copy of the container's layout: it must be this one.
static_assert(destinationrules::containerHeaderBytes==headerBytes&&destinationrules::containerTagBytes==tagBytes&&destinationrules::containerChunkBytes==chunkBytes&&destinationrules::containerMetaBytes==4+maximumMetaBytes);
static_assert(inlineLimit==67108864LL,"destinationrules::EncryptedForms' default inline limit");
destinationrules::EncryptedForms encryptedForms(qint64 inlineLimit) {
 // The page around its data element; a split page names a data file of EncryptJob::randomName's length.
 static const qint64 inlineFrame=pagePrefix(false).size()+dataOpen(false).size()+dataClose().size()+pageSuffix().size();
 static const qint64 splitFrame=pagePrefix(true).size()+dataOpen(true,QStringLiteral("AAAAAAAAAAAA.bin")).size()+dataClose().size()+pageSuffix().size();
 return {inlineFrame,splitFrame,inlineLimit};
}
EncryptedSize encryptedSize(qint64 fileBytes,bool split) {
 const auto sizes=destinationrules::encryptedSizes(encryptedForms(),fileBytes,split);
 return {sizes.page,sizes.data};
}
Error parsePage(const QByteArray& page,ParsedPage& parsed) {
 // The current viewer first, then each earlier one; only viewers that show pages have the plain form.
 struct Candidate {QByteArray sha,bytes;bool pages;};
 QList<Candidate> candidates;
 if(viewerIntact())candidates.append({QByteArray(viewerSha256),viewer(),true});
 for(int i=0;i<earlierViewerCount;++i){const QByteArray pin(earlierViewerSha256[i]);const auto bytes=earlierViewer(pin);if(!bytes.isEmpty())candidates.append({pin,bytes,viewerShowsPages(pin)});}
 for(const auto& candidate:candidates) {
  const auto at=candidate.bytes.indexOf(marker);
  const auto head=candidate.bytes.left(at),suffix=candidate.bytes.mid(at+marker.size());
  if(!page.endsWith(suffix))continue;
  for(const bool split:{false,true}) {
   auto prefix=head;if(split)prefix.replace(inlineCsp,splitCsp);
   if(!page.startsWith(prefix)||page.size()<prefix.size()+suffix.size())continue;
   const auto element=page.mid(prefix.size(),page.size()-prefix.size()-suffix.size());
   if(!element.endsWith(dataClose()))return changed();
   if(split) {
    if(!element.startsWith(splitOpen))return changed();
    const auto rest=element.mid(splitOpen.size());const auto end=rest.indexOf("\">");if(end<0)return changed();
    const auto bin=QString::fromLatin1(rest.left(end));
    if(!validBinName(bin)||rest.mid(end+2)!=dataClose())return changed();
    parsed={PageForm::Split,true,bin,{},candidate.sha};return {};
   }
   const bool plain=candidate.pages&&element.startsWith(plainOpen);
   const auto& open=plain?plainOpen:inlineOpen;
   if(!element.startsWith(open))return changed();
   const auto body=element.mid(open.size(),element.size()-open.size()-dataClose().size());
   if(!base64Text(body))return changed();
   parsed={plain?PageForm::Plain:PageForm::Inline,false,{},body,candidate.sha};return {};
  }
 }
 return changed();
}
}
