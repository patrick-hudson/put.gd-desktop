#pragma once
#include <QAccessible>
#include <QStringList>
// What a screen reader is told to say while this is alive (#2977). Qt before 6.8 can't say anything on Linux.
class Announcements {
public:
#if QT_VERSION>=QT_VERSION_CHECK(6,8,0)
 static constexpr bool supported=true;
#else
 static constexpr bool supported=false;
#endif
 Announcements():active_(QAccessible::isActive()){
  said().clear();QAccessible::setActive(true);
  previous_=QAccessible::installUpdateHandler([](QAccessibleEvent* event){
#if QT_VERSION>=QT_VERSION_CHECK(6,8,0)
   if(event->type()==QAccessible::Announcement)said()<<static_cast<QAccessibleAnnouncementEvent*>(event)->message();
#else
   Q_UNUSED(event);
#endif
  });
 }
 ~Announcements(){QAccessible::installUpdateHandler(previous_);QAccessible::setActive(active_);}
 static QStringList& said(){static QStringList list;return list;}
private:
 bool active_;QAccessible::UpdateHandler previous_;
};
