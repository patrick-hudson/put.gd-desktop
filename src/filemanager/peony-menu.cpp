// "Upload with put.gd" and "Upload encrypted with put.gd" (#2119) in Peony's
// folder views and desktop (#1105). Peony loads this plugin into its own
// process, so it only builds the two actions and, when one is chosen, starts
// the launcher with the selection's URIs, unchanged. Built
// against the libpeony interface headers (inline only) and the distro Qt's
// headers without linking either: Qt resolves from Peony, and no libpeony
// symbol is used. QT_NO_VERSION_TAGGING drops the reference a linked QtCore would satisfy.
// #2136: the encrypted action is left out while the resident's marker exists, one
// access() per menu (encrypted-entry.h).
#include <QUrl>
#include <QFileInfo>
#include "encrypted-entry.h"
// The menu text: PUTGD_STR_FILEMANAGER_*, generated from src/strings/en/filemanager.toml.
#include "putgd-strings.h"
#include <menu-plugin-iface.h>
#include <QAction>
#include <QIcon>
#include <QObject>
#include <QProcess>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

namespace {

// The marker under $XDG_DATA_HOME when it is absolute, else ~/.local/share (encrypted-entry.h).
bool encryptedHidden() {
  const char *data=std::getenv("XDG_DATA_HOME"), *home=std::getenv("HOME");
  const std::string base=data && data[0] == '/' ? std::string(data) : std::string(home ? home : "") + "/.local/share";
  return access((base + "/" PUTGD_FM_ENCRYPTED_HIDDEN).c_str(), F_OK) == 0;
}

// The image host's marker (PUTGD_FM_IMAGES_ONLY): whether Upload with put.gd takes every selected item.
bool plainTakes(const QStringList &selection) {
  const char *data=std::getenv("XDG_DATA_HOME"), *home=std::getenv("HOME");
  const std::string base=data && data[0] == '/' ? std::string(data) : std::string(home ? home : "") + "/.local/share";
  std::ifstream marker(base + "/" PUTGD_FM_IMAGES_ONLY);
  if(!marker) return true;
  std::string list((std::istreambuf_iterator<char>(marker)), std::istreambuf_iterator<char>());
  if(list.size() >= 4096) return true;
  for(const auto &uri : selection) {
    // A local folder passes: in "Upload each file" mode its files may all be images; the resident checks them.
    const QUrl url(uri);const QString local=url.isLocalFile()?url.toLocalFile():uri.startsWith(QLatin1Char('/'))?uri:QString();
    if(!local.isEmpty() && QFileInfo(local).isDir()) continue;
    if(!putgd_fm_takes(list.c_str(), uri.toUtf8().constData())) return false;
  }
  return true;
}

class PutgdPeonyMenu : public QObject, public Peony::MenuPluginInterface {
  Q_OBJECT
  // Peony skips a plugin whose metadata version is not its fixed VERSION 3.2.2.
  Q_PLUGIN_METADATA(IID MenuPluginInterface_iid FILE "putgd-peony.json")
  Q_INTERFACES(Peony::MenuPluginInterface)
public:
  PluginType pluginType() override { return MenuPlugin; }
  // Peony keys plugins by name and drops a duplicate, and putgd-peony.json names it the same:
  // an identity, so it stays literal.
  const QString name() override { return QStringLiteral("put.gd Upload Menu Extension"); }
  const QString description() override { return QString::fromUtf8(PUTGD_STR_FILEMANAGER_MENU_UPLOAD_TIP); }
  const QIcon icon() override { return QIcon::fromTheme(QStringLiteral("putgd")); }
  void setEnable(bool enable) override { enabled_=enable; }
  bool isEnable() override { return enabled_; }
  QString testPlugin() override { return name(); }
  // Peony re-parents the returned actions to its menu.
  QList<QAction *> menuActions(Types types, const QString &, const QStringList &selection) override {
    if(selection.isEmpty() || !(types.testFlag(DirectoryView) || types.testFlag(DesktopWindow))) return {};
    const auto action=[this, &selection](const QString& label, const QStringList& options) {
      auto *item=new QAction(icon(), label, nullptr);
      QObject::connect(item, &QAction::triggered, item, [selection, options] {
        QProcess::startDetached(QStringLiteral("/usr/bin/putgd-launcher"), options + QStringList{QStringLiteral("--")} + selection);
      });
      return item;
    };
    QList<QAction *> actions;
    if(plainTakes(selection)) actions << action(QString::fromUtf8(PUTGD_STR_FILEMANAGER_MENU_UPLOAD), {QStringLiteral("--upload")});
    if(!encryptedHidden()) actions << action(QString::fromUtf8(PUTGD_STR_FILEMANAGER_MENU_UPLOAD_ENCRYPTED), {QStringLiteral("--upload"), QStringLiteral("--encrypt")});
    return actions;
  }
private:
  bool enabled_=true;
};

}

#include "peony-menu.moc"
