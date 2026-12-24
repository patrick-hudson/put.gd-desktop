#pragma once
#include "Theme.h"
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <utility>

namespace putgd {
// The interface's colour scheme (#60 phase 1): preferences.appearance.theme is
// "system" (the default), "dark" or "light", and "system" follows the desktop
// live. The desktop's preference comes from, in order: the XDG portal's
// org.freedesktop.appearance color-scheme; the portal's GNOME interface
// color-scheme; Plasma's kdeglobals window colour; on GNOME and Cinnamon, the
// portal's GTK theme name; Qt 6.5+ style hints; and the portal's GTK theme
// name as a final fallback when Qt has no hint. When nothing says, it stays
// dark.
class Appearance final:public QObject {
 Q_OBJECT
public:
 // Which process applies the result: the interface switches the active Theme
 // scheme; the resident only resolves it for putgd-record (#198), whose
 // overlays it passes on, and keeps its own styling.
 enum class Role {Interface,Resolver};
 explicit Appearance(QObject* parent=nullptr,Role role=Role::Interface);
 // "system", "dark" or "light"; anything else reads as "system".
 void setPreference(const QString&);
 QString preference()const{return preference_;}
 Theme::Scheme scheme()const;
 // Setting, desktop preference and its source, the resolved scheme and its tokens.
 QJsonObject state()const;
 struct Inputs {
  int qt=0;      // 1 light, 2 dark (Qt::ColorScheme), 0 unknown
  int portal=0;  // org.freedesktop.appearance color-scheme: 1 dark, 2 light, 0 none
  QString gnomeScheme,gtkTheme,kdeglobals;bool kde=false,gtkDesktop=false;
 };
 // The desktop's preference ("dark", "light" or "" when nothing says) and
 // which input decided it.
 static std::pair<QString,QString> decide(const Inputs&);
signals:
 void changed();
private:
 void readPortal();
 void readKde();
 void evaluate();
 Role role_;
 QString preference_="system",desktop_,source_;
 Theme::Scheme resolved_=Theme::Scheme::Dark;
 Inputs inputs_;
 QFileSystemWatcher watcher_;QTimer debounce_;
 class PortalSettings* portal_=nullptr;
};
}
