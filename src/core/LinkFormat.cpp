#include "LinkFormat.h"
#include "Operation.h"
#include <QRegularExpression>
#include <QUrl>
namespace putgd::linkformat {
namespace {
// Image types every current browser draws when the link is opened.
bool drawnType(const QString& mime) {
 static const QStringList types{"image/png","image/jpeg","image/gif","image/webp","image/avif","image/bmp","image/svg+xml"};
 return types.contains(mime.toLower());
}
bool imagePath(const QString& url) {
 static const QStringList suffixes{".png",".jpg",".jpeg",".gif",".webp",".avif",".bmp",".svg"};
 const auto path=QUrl(url).path().toLower();
 for(const auto& suffix:suffixes)if(path.endsWith(suffix))return true;
 return false;
}
// One line of text: a name can't hold a line break, but keep a pasted list one link per line.
QString oneLine(QString text) {
 for(auto& c:text)if(c.category()==QChar::Other_Control||c==QChar::LineSeparator||c==QChar::ParagraphSeparator)c=QLatin1Char(' ');
 return text.simplified();
}
// CommonMark lets a backslash escape any ASCII punctuation. These are the ones that could
// end the link text, start emphasis, code, raw HTML or an entity, or break a table cell.
QString markdownText(const QString& text) {
 static const QString special=QStringLiteral("\\`*_[]<>&!|~#");
 QString out;out.reserve(text.size()+8);
 for(const auto c:text){if(special.contains(c))out+=QLatin1Char('\\');out+=c;}
 return out;
}
// A destination in angle brackets may hold spaces and parentheses; only <, > and a
// line break can't appear there, so those are percent-encoded. A destination also decodes
// character references, so an & that starts one is escaped and the link stays the recorded URL.
QString markdownUrl(const QString& url) {
 bool plain=true;for(const auto c:url)if(c.isSpace()||c==QLatin1Char('(')||c==QLatin1Char(')')||c==QLatin1Char('<')||c==QLatin1Char('>')||c==QLatin1Char('\\')){plain=false;break;}
 static const QRegularExpression reference(QStringLiteral("&(?=#?[A-Za-z0-9]+;)"));
 QString out;out.reserve(url.size()+2);
 for(qsizetype at=0;at<url.size();++at) {
  const auto c=url.at(at);
  if(c==QLatin1Char('&')&&reference.match(url,at,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption).hasMatch())out+=QLatin1Char('\\');
  if(plain)out+=c;
  else if(c==QLatin1Char('<'))out+=QStringLiteral("%3C");
  else if(c==QLatin1Char('>'))out+=QStringLiteral("%3E");
  else if(c==QLatin1Char('\n'))out+=QStringLiteral("%0A");
  else if(c==QLatin1Char('\r'))out+=QStringLiteral("%0D");
  else out+=c;
 }
 return plain?out:QString(QLatin1Char('<')+out+QLatin1Char('>'));
}
QString html(const QString& text) {return text.toHtmlEscaped().replace(QLatin1Char('\''),QStringLiteral("&#39;"));}
}
const QStringList& names() {static const QStringList list{"link","markdown","html"};return list;}
bool valid(const QString& format) {return names().contains(format);}
bool showsImage(const QString& mime,const QString& provider,const QString& url,bool encrypted) {
 if(encrypted||!drawnType(mime))return false;
 static const QStringList direct{"s3","backblaze-b2","cloudflare-r2","webdav","sftp"};
 if(direct.contains(provider))return true;
 return provider==QLatin1String("custom-http")&&imagePath(url);
}
bool showsImage(const OperationItem& item) {return showsImage(item.artifact.mime,item.receipt.destination.providerId,item.receipt.directUrl,item.encrypted());}
QString text(const QString& url,const QString& label,bool image,const QString& format) {
 if(url.isEmpty()||format==QLatin1String("link")||!valid(format))return url;
 auto name=oneLine(label);
 if(name.isEmpty())name=QStringLiteral("file");
 if(format==QLatin1String("markdown"))return (image?QStringLiteral("!["):QStringLiteral("["))+markdownText(name)+QStringLiteral("](")+markdownUrl(url)+QLatin1Char(')');
 return image?QStringLiteral("<img src=\"%1\" alt=\"%2\">").arg(html(url),html(name)):QStringLiteral("<a href=\"%1\">%2</a>").arg(html(url),html(name));
}
QString text(const OperationItem& item,const QString& format) {
 const auto url=item.link();
 return text(url,item.encrypted()?QStringLiteral("Encrypted file"):item.artifact.name,showsImage(item),format);
}
QString recordText(const QJsonObject& record,const QString& format) {
 const bool encrypted=record.value("encrypted").toBool();const auto url=record.value("link").toString();
 const auto provider=record.value("receipt").toObject().value("destination").toObject().value("providerId").toString();
 return text(url,encrypted?QStringLiteral("Encrypted file"):record.value("name").toString(),showsImage(record.value("mime").toString(),provider,url,encrypted),format);
}
}
