#include "SensitiveText.h"
#include "core/StringsList.h"
#include <QHash>
#include <QStringList>
#include "putgd/strings/core.h"

namespace putgd {
QString describeSensitive(const QList<QPair<QString,int>>& found,bool counted){
 namespace text=strings::core::sensitive_text;
 // Each kind as a whole plural entry: without counted, one item reads "a card number".
 using Phrase=QString(*)(qint64);
 static const QHash<QString,QPair<Phrase,Phrase>> phrases{
  {"card",{text::card,text::card_counted}},{"key",{text::key,text::key_counted}},{"email",{text::email,text::email_counted}},
  {"phone",{text::phone,text::phone_counted}},{"ip",{text::ip,text::ip_counted}},{"list",{text::list,text::list_counted}},
  {"qr_otp",{text::qr_otp,text::qr_otp_counted}},{"qr_wifi",{text::qr_wifi,text::qr_wifi_counted}},{"qr_key",{text::qr_key,text::qr_key_counted}}};
 QStringList parts;
 for(const auto& [category,count]:found){
  if(count<1)continue;
  if(category=="name")parts<<text::name();
  else if(const auto phrase=phrases.find(category);phrase!=phrases.end())parts<<(counted?phrase->second:phrase->first)(count);
 }
 return strings::list(parts,strings::Conjunction::And);
}
QList<QPair<QString,int>> withCodes(QList<QPair<QString,int>> found,const QJsonObject& codes){
 int total=0;for(const auto* kind:{"otp","wifi","key"})total+=qMax(0,codes[kind].toInt());
 if(total<1)return found;
 for(auto& [category,count]:found)if(category=="key"&&count>=total){
  count-=total;
  for(const auto* kind:{"otp","wifi","key"})if(codes[kind].toInt()>0)found.append({QStringLiteral("qr_")+QLatin1String(kind),codes[kind].toInt()});
  break;
 }
 return found;
}
QString coveredSentence(const QJsonObject& covered){
 // In the editor's order, whatever order the counts arrive in.
 QList<QPair<QString,int>> found;
 for(const auto* category:{"email","phone","ip","card","key","name","list"})if(covered[category].toInt()>0)found.append({QString::fromLatin1(category),covered[category].toInt()});
 const auto text=describeSensitive(found,true);
 return text.isEmpty()?QString():putgd::strings::core::sensitive_text::covered_text(text);
}
}
