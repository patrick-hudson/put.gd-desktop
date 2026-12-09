#pragma once
#include "core/Error.h"
#include <QList>
#include <QString>
#include <optional>
#include "putgd/strings/platform.h"

namespace putgd {
// A window as the toplevel protocols describe it. ext-foreign-toplevel-list-v1
// gives the identifier capture uses; wlr-foreign-toplevel-management gives the
// activated state. Neither gives a PID or geometry.
struct WaylandToplevel {
 QString identifier,appId,title;
 bool activated=false;
};
// The active window: the one ext handle whose app ID and title match the one
// activated wlr handle. Anything but exactly one match is capture_target.
inline std::optional<WaylandToplevel> matchActiveToplevel(const QList<WaylandToplevel>& ext,const QList<WaylandToplevel>& wlr,Error& error){
 error={};
 QList<WaylandToplevel> active;for(const auto& window:wlr)if(window.activated)active.append(window);
 if(active.size()!=1){error={"capture_target",active.isEmpty()?putgd::strings::platform::toplevel_match::no_window_is_active():putgd::strings::platform::toplevel_match::more_than_one_window_reports(),active.isEmpty()?QJsonObject{{"active",0},{"reason","no_active_window"}}:QJsonObject{{"active",int(active.size())}}};return {};}
 QList<WaylandToplevel> matches;
 for(const auto& window:ext)if(window.appId==active.first().appId&&window.title==active.first().title&&!window.identifier.isEmpty())matches.append(window);
 if(matches.size()!=1){error={"capture_target",matches.isEmpty()?putgd::strings::platform::toplevel_match::the_active_window_has_no():putgd::strings::platform::toplevel_match::more_than_one_window_matches(),{{"matches",int(matches.size())}}};return {};}
 auto match=matches.first();match.activated=true;return match;
}
// put.gd's own windows, by app ID (Wayland gives no PID for a toplevel).
inline bool putgdAppId(const QString& appId){
 return appId=="putgd"||appId=="putgd-ui"||appId=="putgd-record"||appId=="putgd-region";
}
}
