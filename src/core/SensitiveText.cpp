#include "SensitiveText.h"
#include "core/StringsList.h"
#include <QStringList>
#include "putgd/strings/core.h"

namespace putgd {
QString describeSensitive(const QList<QPair<QString,int>>& found,bool counted){
 // Each kind as a whole plural entry: without counted, one item reads "a card number".
 const auto phrase=[counted](const QString& category,int count)->QString{
  if(category=="card")return counted?strings::core::sensitive_text::card_counted(count):strings::core::sensitive_text::card(count);
  if(category=="key")return counted?strings::core::sensitive_text::key_counted(count):strings::core::sensitive_text::key(count);
  if(category=="email")return counted?strings::core::sensitive_text::email_counted(count):strings::core::sensitive_text::email(count);
  if(category=="phone")return counted?strings::core::sensitive_text::phone_counted(count):strings::core::sensitive_text::phone(count);
  if(category=="ip")return counted?strings::core::sensitive_text::ip_counted(count):strings::core::sensitive_text::ip(count);
  if(category=="list")return counted?strings::core::sensitive_text::list_counted(count):strings::core::sensitive_text::list(count);
  if(category=="qr_otp")return counted?strings::core::sensitive_text::qr_otp_counted(count):strings::core::sensitive_text::qr_otp(count);
  if(category=="qr_wifi")return counted?strings::core::sensitive_text::qr_wifi_counted(count):strings::core::sensitive_text::qr_wifi(count);
  if(category=="qr_key")return counted?strings::core::sensitive_text::qr_key_counted(count):strings::core::sensitive_text::qr_key(count);
  if(category=="qr_payment")return counted?strings::core::sensitive_text::qr_payment_counted(count):strings::core::sensitive_text::qr_payment(count);
  return {};
 };
 QStringList parts;
 for(const auto& [category,count]:found){
  if(count<1)continue;
  if(category=="name")parts<<strings::core::sensitive_text::name();
  else if(const auto text=phrase(category,count);!text.isEmpty())parts<<text;
 }
 return strings::list(parts,strings::Conjunction::And);
}
QList<QPair<QString,int>> withCodes(QList<QPair<QString,int>> found,const QJsonObject& codes){
 const auto split=[&](const char* category,std::initializer_list<const char*> kinds){
  int total=0;for(const auto* kind:kinds)total+=qMax(0,codes[kind].toInt());
  if(total<1)return;
  for(auto& [name,count]:found)if(name==QLatin1String(category)&&count>=total){
   count-=total;
   for(const auto* kind:kinds)if(codes[kind].toInt()>0)found.append({QStringLiteral("qr_")+QLatin1String(kind),codes[kind].toInt()});
   break;
  }
 };
 split("key",{"otp","wifi","key"});
 split("card",{"payment"});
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
