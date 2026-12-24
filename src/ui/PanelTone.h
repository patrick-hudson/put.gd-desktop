#pragma once
#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <utility>

namespace putgd {
// Whether the panel that shows the tray icon is light (#60 item 5). The panel,
// not the app theme, decides the tray tint: GNOME Shell's top bar is dark in
// both schemes; Plasma's follows the Plasma style, whose own colours win when
// it ships them (Breeze Dark, Kubuntu) and the colour scheme otherwise;
// Cinnamon's follows its desktop theme; Budgie's follows its built-in theme,
// dark-theme switch and GTK theme (#3891); Omarchy's bar takes its colour from the
// Omarchy theme (#2928), and Waybar's comes from its style sheet (#3415). Unknown desktops keep the dark-panel tint put.gd
// always used.
class PanelTone final:public QObject {
 Q_OBJECT
public:
 explicit PanelTone(QObject* parent=nullptr);
 bool light()const{return light_;}
 QString source()const{return source_;}
 // plasmarc and kdeglobals are the first files in the configuration cascade
 // (~/.config, ~/.config/kdedefaults, XDG_CONFIG_DIRS) that set the value;
 // styleColors is the Plasma style's own "colors" file, when it has one.
 // omarchyShell holds Omarchy's shell.toml files, the user's own first, and
 // omarchyColors the current theme's colors.toml. waybarStyle is Waybar's
 // style.css with what it imports.
 struct Inputs {QString desktop,plasmarc,kdeglobals,cinnamonTheme,styleColors;QStringList omarchyShell;QString omarchyColors,waybarStyle,budgieBuiltin,budgieDark,gtkTheme;};
 // The Plasma style named by the configuration cascade ("default" when none is).
 static QString plasmaStyle();
 // One KDE setting: `key` in [group] of the first file in the cascade above that sets it, or empty.
 static QString kdeSetting(const QString& file,const QString& group,const QString& key);
 // The rules alone: light or not, and which input decided it.
 static std::pair<bool,QString> decide(const Inputs&);
 // Whether a dconf change notice (ca.desrt.dconf.Writer Notify: a key or
 // directory prefix and the paths under it) touches the Cinnamon or Budgie panel theme.
 static bool cinnamonThemeChanged(const QString& prefix,const QStringList& changes);
 static bool budgieThemeChanged(const QString& prefix,const QStringList& changes);
signals:
 void changed();
private slots:
 void dconfNotified(const QString& prefix,const QStringList& changes,const QString& tag);
private:
 void refresh();
 void settle(const Inputs&);
 bool light_=false;QString source_="default";quint64 generation_=0;
 QFileSystemWatcher watcher_;QTimer debounce_;
};
}
