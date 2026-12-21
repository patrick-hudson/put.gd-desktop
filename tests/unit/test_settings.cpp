#include "core/SettingsService.h"
#include "core/Shorteners.h"
#include "core/CommandText.h"
#include "core/TextJobProtocol.h"
#include "core/CpuShare.h"
#include "core/PosterJob.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include "fixtures/Waits.h"
#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif

class SettingsContract final : public QObject {
    Q_OBJECT
    static void replace(const QString& path, const QByteArray& bytes) {
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        QVERIFY(file.commit());
    }
    static QByteArray read(const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return {};
        return file.readAll();
    }
#ifdef Q_OS_UNIX
    // While it lives, no file this process writes can grow past the limit.
    struct FileSizeLimit {
        explicit FileSizeLimit(rlim_t bytes) : handler(std::signal(SIGXFSZ, SIG_IGN)) {
            rlimit small{};
            if (getrlimit(RLIMIT_FSIZE, &before)) return;
            small = before;
            small.rlim_cur = bytes;
            set = !setrlimit(RLIMIT_FSIZE, &small);
        }
        ~FileSizeLimit() {
            if (set) setrlimit(RLIMIT_FSIZE, &before);
            std::signal(SIGXFSZ, handler);
        }
        rlimit before{};
        void (*handler)(int);
        bool set = false;
    };
#endif
    static QStringList unreadableCopies(const QString& folder) {
        return QDir(folder).entryList({"config.unreadable-*"}, QDir::Files | QDir::Hidden, QDir::Name);
    }
private slots:
    void shortenerCannotReceiveAccessLinksOrReuseAKeyOnAnotherServer() {
        using namespace putgd;
        const auto validator = [](auto, auto) { return Error{}; };
        auto doc = Settings::developmentTemplate();
        auto profile = doc["profiles"].toArray().first().toObject();
        profile["shortener"] = "team";
        QJsonObject def{{"id", "team"}, {"label", "Team"}, {"service", "shlink"}, {"baseUrl", "https://short.example"}};
        doc["profiles"] = QJsonArray{profile};
        doc["shorteners"] = QJsonArray{def};
        QVERIFY(!Settings::validate(doc, validator));
        QCOMPARE(shorteners::service("kutt")->base, QString("https://kutt.to"));
        auto clipboard = doc;
        clipboard["clipboardShortener"] = "team";
        QVERIFY(!Settings::validate(clipboard, validator));
        for (const auto value : QJsonArray{"missing", true}) {
            clipboard["clipboardShortener"] = value;
            QCOMPARE(Settings::validate(clipboard, validator).details["path"].toString(), QString("/clipboardShortener"));
        }
        clipboard["clipboardShortener"] = QJsonValue::Null;
        QVERIFY(!Settings::validate(clipboard, validator));
        auto actions = clipboard["actions"].toObject();
        actions["shorten"] = QJsonObject{{"shortcut", ""}, {"destination", "upload"}};
        clipboard["actions"] = actions;
        QVERIFY(Settings::validate(clipboard, validator));
        auto retired = def;
        retired["service"] = "kutt";
        for (const auto host : {"https://kutt.it", "https://API.KUTT.IT.:443/root"}) {
            retired["baseUrl"] = host;
            doc["shorteners"] = QJsonArray{retired};
            QVERIFY(Settings::validate(doc, validator).message.contains("https://kutt.to"));
            QVERIFY(!shorteners::valid(retired));
        }
        doc["shorteners"] = QJsonArray{def};
        auto settings = profile["settings"].toObject();
        for (const auto mode : {"presigned", "authorized", "signed"}) {
            settings["linkMode"] = mode;
            profile["settings"] = settings;
            doc["profiles"] = QJsonArray{profile};
            QCOMPARE(Settings::validate(doc, validator).details["path"].toString(), QString("/profiles/shortener"));
        }
        const auto ref = shorteners::reference(def);
        def["label"] = "New label";
        QCOMPARE(shorteners::reference(def), ref);
        def["baseUrl"] = "https://other.example";
        QVERIFY(shorteners::reference(def) != ref);
        def["token"] = "synthetic";
        QVERIFY(!shorteners::valid(def));
    }
    void independentAnnotationDefaults() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), {}));
        QVERIFY(service.snapshot().annotationDefaults.isEmpty());
        const auto patch = [&](const QString& key, const QJsonValue& profile) {
            return service.patch({{"preferences", QJsonObject{{"annotationDefaults", QJsonObject{{key, profile}}}}}}, service.revision());
        };
        const auto get = [&](const QString& key) { return service.snapshot().annotationDefaults.value(key).toObject(); };
        const QJsonObject photo{{"step", QJsonObject{{"color", "#228844"}, {"size", 52}}},
                                {"arrow", QJsonObject{{"color", "#0066cc"}, {"size", 7}}},
                                {"blur", QJsonObject{{"pixelate", true}}}, {"text", QJsonObject{{"font", "Serif"}}}};
        QVERIFY(patch("photo", photo));
        QVERIFY(patch("video", "mirror"));
        const auto copied = get("video");
        QCOMPARE(copied["step"], photo["step"]);
        QCOMPARE(copied["arrow"], photo["arrow"]);
        QCOMPARE(copied["blur"].toObject(), QJsonObject({{"size", 12}}));
        QVERIFY(!copied["text"].toObject().contains("font"));
        QVERIFY(patch("video", QJsonObject{{"step", QJsonObject{{"size", 64}}}}));
        QCOMPARE(get("photo"), photo);
        QVERIFY(patch("photo", "mirror"));
        QCOMPARE(get("photo")["step"].toObject()["size"].toInt(), 64);
        QCOMPARE(get("photo")["text"].toObject()["font"].toString(), QString("Serif"));
        QVERIFY(get("photo")["blur"].toObject()["pixelate"].toBool());
        const auto saved = service.snapshot().annotationDefaults;
        for (const auto& bad : QList<QJsonObject>{
                 {{"redact", QJsonObject{{"color", "#ffffff"}}}}, {{"step", QJsonObject{{"size", 15}}}},
                 {{"arrow", QJsonObject{{"size", 1.5}}}}, {{"pen", QJsonObject{{"color", "#ff000080"}}}},
                 {{"highlighter", QJsonObject{{"size", 4}}}}, {{"blur", QJsonObject{{"pixelate", true}}}},
                 {{"text", QJsonObject{{"font", "Serif"}}}}, {{"text", QJsonObject{{"size", 201}}}}})
            QCOMPARE(patch("video", bad).error.code, QString("config_invalid"));
        QCOMPARE(putgd::SettingsService(path).snapshot().annotationDefaults, saved);
        QVERIFY(patch("video", "reset"));
        QVERIFY(get("video").isEmpty());
        QCOMPARE(get("photo"), saved["photo"].toObject());
    }
 // Every surface writes a hotkey through hotkeyText: Shift with a digit or symbol keeps
 // the unshifted key (Ctrl+Shift+1), the form the recorder stores (#504), never Ctrl+!.
 void hotkeyTextKeepsShiftAndTheUnshiftedKey_data() {
  QTest::addColumn<QString>("portable");QTest::addColumn<QString>("shown");
  for(const char* key:{"Ctrl+Shift+1","Ctrl+Shift+4","Ctrl+Shift+/","Ctrl+Shift+;","Alt+Shift+7","Meta+Shift+-","Ctrl+Alt+Shift+0","Ctrl+Shift+F12"})QTest::newRow(key)<<QString(key)<<QString(key);
  QTest::newRow("unbound")<<QString()<<QString();
  QTest::newRow("not a key")<<QString("Ctrl+Nonsense+Key")<<QString("Ctrl+Nonsense+Key");
 }
 void hotkeyTextKeepsShiftAndTheUnshiftedKey() {
  QFETCH(QString,portable);QFETCH(QString,shown);
  QCOMPARE(putgd::commandtext::hotkeyText(portable),shown);
 }
 // The desktop's report of a binding reads as the configured key when it holds what was asked,
 // in the desktop's own form or not; KDE's effective chord depends on the layout's Shift level.
 void boundHotkeysNameTheConfiguredKey_data() {
  QTest::addColumn<QJsonObject>("entry");QTest::addColumn<QStringList>("keys");
  const auto entry=[](const QString& requested,const QString& effective,const QJsonValue& actual){QJsonObject e{{"requested",requested},{"actual",actual},{"bound",true}};if(!effective.isNull())e["effective"]=effective;return e;};
  QTest::newRow("KDE us Shift+1")<<entry("Ctrl+Shift+1","Ctrl+!",QJsonArray{"Ctrl+!"})<<QStringList{"Ctrl+Shift+1"};
  QTest::newRow("KDE us Shift+/")<<entry("Ctrl+Shift+/","Ctrl+?",QJsonArray{"Ctrl+?"})<<QStringList{"Ctrl+Shift+/"};
  QTest::newRow("KDE de Shift+7")<<entry("Ctrl+Shift+7","Ctrl+/",QJsonArray{"Ctrl+/"})<<QStringList{"Ctrl+Shift+7"};
  QTest::newRow("KDE de Shift+0")<<entry("Ctrl+Shift+0","Ctrl+=",QJsonArray{"Ctrl+="})<<QStringList{"Ctrl+Shift+0"};
  QTest::newRow("KDE fr dollar")<<entry("Ctrl+Shift+$","Ctrl+£",QJsonArray{"Ctrl+£"})<<QStringList{"Ctrl+Shift+$"};
  QTest::newRow("X11 string")<<entry("Ctrl+Shift+1",QString(),QJsonValue("Ctrl+Shift+1"))<<QStringList{"Ctrl+Shift+1"};
  QTest::newRow("portal as asked")<<entry("Ctrl+Shift+1","Ctrl+Shift+1",QJsonArray{"Ctrl+Shift+1"})<<QStringList{"Ctrl+Shift+1"};
  QTest::newRow("rebound in the desktop")<<entry("Ctrl+Shift+1","Ctrl+Shift+1",QJsonArray{"Meta+P"})<<QStringList{"Meta+P"};
  QTest::newRow("two chords")<<entry("Ctrl+Shift+1","Ctrl+!",QJsonArray{"Ctrl+!","Meta+P",""})<<QStringList{"Ctrl+Shift+1","Meta+P"};
  QTest::newRow("nothing held")<<entry("Ctrl+Shift+1","Ctrl+!",QJsonArray{})<<QStringList{};
 }
 void boundHotkeysNameTheConfiguredKey() {
  QFETCH(QJsonObject,entry);QFETCH(QStringList,keys);
  QCOMPARE(putgd::commandtext::boundHotkeys(entry),keys);
 }
 // The tray, the window's menus and the scrolling bar name a key only where the desktop confirms the configured one.
 void boundHotkeyNeedsAConfirmedBindingForTheConfiguredKey() {
  using putgd::commandtext::boundHotkey;
  const QJsonObject kde{{"requested","Ctrl+Shift+1"},{"effective","Ctrl+!"},{"actual",QJsonArray{"Ctrl+!"}},{"bound",true},{"state","bound"}};
  const auto status=[](const QJsonObject& entry,bool available=true){return QJsonObject{{"available",available},{"bindings",QJsonObject{{"region",entry}}}};};
  QCOMPARE(boundHotkey(status(kde),"region","Ctrl+Shift+1"),QString("Ctrl+Shift+1"));
  QCOMPARE(boundHotkey(status(kde,false),"region","Ctrl+Shift+1"),QString());
  QCOMPARE(boundHotkey(status(kde),"region","Ctrl+Shift+2"),QString());  // a new key the desktop hasn't confirmed yet
  QCOMPARE(boundHotkey(status(kde),"window","Ctrl+Shift+1"),QString());
  auto pending=kde;pending["bound"]=false;pending["state"]="pending";QCOMPARE(boundHotkey(status(pending),"region","Ctrl+Shift+1"),QString());
  auto failed=kde;failed["error"]=QJsonObject{{"code","shortcut_conflict"}};QCOMPARE(boundHotkey(status(failed),"region","Ctrl+Shift+1"),QString());
  QCOMPARE(boundHotkey({},"region","Ctrl+Shift+1"),QString());
 }
 // #1759: deletion goes through the destination this picks; a wrong match deletes from the wrong place.
 void receiptsFindTheirCurrentDestination(){
  const QJsonObject s3{{"providerId","s3"},{"profileId","old"},{"settings",QJsonObject{{"endpoint","https://S3.example.com/"},{"addressing","path"},{"bucket","shots"}}}};
  const QJsonObject same{{"id","old"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://elsewhere.example.com"},{"bucket","other"}}}};
  const QJsonObject readded{{"id","new"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://s3.example.com"},{"addressing","path"},{"bucket","shots"}}}};
  const QJsonObject otherBucket{{"id","b"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://s3.example.com"},{"addressing","path"},{"bucket","shots2"}}}};
  const QJsonObject otherService{{"id","r"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"bucket","shots"}}}};
  QCOMPARE(putgd::Settings::profileForDestination(s3,{same,readded})["id"].toString(),QString("old"));
  QCOMPARE(putgd::Settings::profileForDestination(s3,{otherBucket,readded})["id"].toString(),QString("new"));
  QVERIFY(putgd::Settings::profileForDestination(s3,{otherBucket,otherService}).isEmpty());
  QVERIFY(putgd::Settings::profileForDestination(s3,{}).isEmpty());
  // #1778: addressing picks the host S3 requests go to, and an IPv6 literal keeps its brackets.
  QVERIFY(putgd::Settings::profileForDestination(s3,{QJsonObject{{"id","v"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://s3.example.com"},{"addressing","virtual"},{"bucket","shots"}}}}}).isEmpty());
  const QJsonObject r2{{"providerId","s3"},{"profileId","gone"},{"settings",QJsonObject{{"endpoint","https://acct.r2.cloudflarestorage.com"},{"addressing","path"},{"bucket","shots"}}}};
  QCOMPARE(putgd::Settings::profileForDestination(r2,{QJsonObject{{"id","a"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://acct.r2.cloudflarestorage.com"},{"addressing","auto"},{"bucket","shots"}}}}})["id"].toString(),QString("a"));
  const QJsonObject aws{{"providerId","s3"},{"profileId","gone"},{"settings",QJsonObject{{"endpoint","https://s3.us-east-2.amazonaws.com"},{"addressing","path"},{"bucket","shots"}}}};
  QVERIFY(putgd::Settings::profileForDestination(aws,{QJsonObject{{"id","c"},{"provider","s3"},{"settings",QJsonObject{{"endpoint","https://s3.us-east-2.amazonaws.com"},{"addressing","auto"},{"bucket","shots"}}}}}).isEmpty());
  const QJsonObject ipv6{{"providerId","backblaze-b2"},{"profileId","gone"},{"settings",QJsonObject{{"apiUrl","https://[2001:db8::1]:443"},{"bucket","shots"}}}};
  QVERIFY(putgd::Settings::profileForDestination(ipv6,{QJsonObject{{"id","u"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"apiUrl","https://[2001:db8::1:443]"},{"bucket","shots"}}}}}).isEmpty());
  QCOMPARE(putgd::Settings::profileForDestination(ipv6,{QJsonObject{{"id","t"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"apiUrl","https://[2001:DB8::1]:443/"},{"bucket","shots"}}}}})["id"].toString(),QString("t"));
  // A path compares exactly (a key must never go to another tenant's path); a custom uploader never moves.
  const QJsonObject b2{{"providerId","backblaze-b2"},{"profileId","gone"},{"settings",QJsonObject{{"apiUrl","https://API.example.com/Tenant-A"},{"bucket","shots"}}}};
  QVERIFY(putgd::Settings::profileForDestination(b2,{QJsonObject{{"id","x"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"apiUrl","https://api.example.com/tenant-a"},{"bucket","shots"}}}}}).isEmpty());
  QCOMPARE(putgd::Settings::profileForDestination(b2,{QJsonObject{{"id","y"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"apiUrl","https://api.example.com/Tenant-A/"},{"bucket","shots"}}}}})["id"].toString(),QString("y"));
  const QJsonObject nested{{"providerId","backblaze-b2"},{"profileId","gone"},{"settings",QJsonObject{{"apiUrl","https://api.example.com/tenant/a"},{"bucket","shots"}}}};
  QVERIFY(putgd::Settings::profileForDestination(nested,{QJsonObject{{"id","w"},{"provider","backblaze-b2"},{"settings",QJsonObject{{"apiUrl","https://api.example.com/tenant%2Fa"},{"bucket","shots"}}}}}).isEmpty());
  const QJsonObject http{{"providerId","custom-http"},{"profileId","gone"},{"settings",QJsonObject{{"requestUrl","https://up.example.com/upload"}}}};
  QVERIFY(putgd::Settings::profileForDestination(http,{QJsonObject{{"id","z"},{"provider","custom-http"},{"settings",QJsonObject{{"requestUrl","https://up.example.com/upload"}}}}}).isEmpty());
 }
    void previewBudgetPreservesExistingLimits() {
        auto doc=putgd::Settings::defaults();
        auto defaults=putgd::Settings::fromValidated(doc);
        QCOMPARE(defaults.previewCacheBytes,1073741824LL);
        QVERIFY(defaults.keepHistoryThumbnails);
        auto retention=doc["retention"].toObject();
        for(auto bytes:{0,268435456,123456789}){
            retention["previewCacheBytes"]=bytes;doc["retention"]=retention;
            QCOMPARE(putgd::Settings::fromValidated(doc).previewCacheBytes,bytes);
        }
    }
    void historyPreviewQualityDefaultsToHigh() {
        auto doc=putgd::Settings::developmentTemplate();
        auto preferences=doc["preferences"].toObject();
        preferences.remove("historyPreviewQuality");doc["preferences"]=preferences;
        QVERIFY(putgd::Settings::fromValidated(doc).highResolutionPreviews);
        preferences["historyPreviewQuality"]="unknown";doc["preferences"]=preferences;
        const auto error=putgd::Settings::validate(doc,[](const QString&,const QJsonObject&){return putgd::Error{};});
        QCOMPARE(error.details["path"].toString(),QString("/preferences/historyPreviewQuality"));
    }
    void startupUnlockAndRecentColorPreferencesAreOptionalAndBounded() {
        auto doc=putgd::Settings::developmentTemplate();auto validator=[](const QString&,const QJsonObject&){return putgd::Error{};};
        QVERIFY(!putgd::Settings::validate(doc,validator));
        const auto defaults=putgd::Settings::fromValidated(doc);QVERIFY(defaults.unlockCredentialsAtStartup);QVERIFY(defaults.editorRecentColors.isEmpty());
        auto preferences=doc["preferences"].toObject();
        preferences["unlockCredentialsAtStartup"]=false;preferences["editorRecentColors"]=QJsonArray{"#a1b2c3","#000000"};doc["preferences"]=preferences;
        QVERIFY(!putgd::Settings::validate(doc,validator));
        const auto chosen=putgd::Settings::fromValidated(doc);QVERIFY(!chosen.unlockCredentialsAtStartup);QCOMPARE(chosen.editorRecentColors,QStringList({"#a1b2c3","#000000"}));
        const QList<QJsonValue> invalid{QJsonArray{"#A1B2C3"},QJsonArray{"red"},QJsonArray{1},QJsonArray{"#1","#2"},QJsonValue("#a1b2c3")};
        for(const auto& colors:invalid){preferences["editorRecentColors"]=colors;doc["preferences"]=preferences;QCOMPARE(putgd::Settings::validate(doc,validator).code,QString("config_invalid"));}
        QJsonArray seven;for(int i=0;i<7;++i)seven.append(QString("#00000%1").arg(i));preferences["editorRecentColors"]=seven;doc["preferences"]=preferences;QVERIFY(putgd::Settings::validate(doc,validator));
        preferences.remove("editorRecentColors");preferences["unlockCredentialsAtStartup"]="yes";doc["preferences"]=preferences;QVERIFY(putgd::Settings::validate(doc,validator));
    }
    void mainCaptureActionRejectsNonCaptureCommands() {
        auto doc=putgd::Settings::developmentTemplate();
        QCOMPARE(putgd::Settings::fromValidated(doc).mainCaptureAction,QString("region"));
        auto prefs=doc["preferences"].toObject();
        for(const auto& bad:QList<QJsonValue>{"clipboard","record",false,QJsonValue::Null}){
            prefs["mainCaptureAction"]=bad;
            doc["preferences"]=prefs;
            const auto error=putgd::Settings::validate(doc,[](auto,auto){return putgd::Error{};});
            QCOMPARE(error.details["path"].toString(),QString("/preferences/mainCaptureAction"));
        }
    }
    // #1937: Unhinged mode is off unless set, and with it off every share is today's.
    void legacyLayoutIsRetiredOnNextSave() {
        QTemporaryDir dir;
        const auto path=dir.filePath("config.json");
        auto doc=putgd::Settings::defaults();
        auto preferences=doc["preferences"].toObject();
        preferences["mainCaptureAction"]="scroll";
        doc["preferences"]=preferences;
        for (bool choice:{true,false}) {
            auto legacy=doc;
            auto old=preferences;
            old["silverUi"]=choice;
            legacy["preferences"]=old;
            const auto bytes=QJsonDocument(legacy).toJson();
            replace(path,bytes);
            putgd::SettingsService service(path);
            QCOMPARE(service.document(),doc);
            QCOMPARE(read(path),bytes);
            QVERIFY(!service.patch({{"preferences",QJsonObject{{"silverUi",choice}}}},service.revision()));
            QVERIFY(service.patch({{"preferences",QJsonObject{{"captureDelaySeconds",5}}}},service.revision()));
            auto expected=doc;
            auto saved=preferences;
            saved["captureDelaySeconds"]=5;
            expected["preferences"]=saved;
            QCOMPARE(QJsonDocument::fromJson(read(path)).object(),putgd::Settings::withoutUnsetKeys(expected));
            QCOMPARE(putgd::SettingsService(path).document(),expected);
        }
        for(const auto& bad:{QJsonValue(1),QJsonValue("true"),QJsonValue(QJsonValue::Null)}){
            preferences["silverUi"]=bad;
            doc["preferences"]=preferences;
            replace(path,QJsonDocument(doc).toJson());
            putgd::SettingsService service(path);
            QVERIFY(service.revision().isEmpty());
        }
    }

    void unhingedModeIsOffByDefaultAndLiftsEachCpuShare() {
        auto doc=putgd::Settings::developmentTemplate();auto validator=[](const QString&,const QJsonObject&){return putgd::Error{};};
        QVERIFY(!doc["preferences"].toObject().contains("unhingedMode"));QVERIFY(!putgd::Settings::fromValidated(doc).unhingedMode);
        auto preferences=doc["preferences"].toObject();preferences["unhingedMode"]=true;doc["preferences"]=preferences;
        QVERIFY(!putgd::Settings::validate(doc,validator));QVERIFY(putgd::Settings::fromValidated(doc).unhingedMode);
        for(const QJsonValue& bad:{QJsonValue(1),QJsonValue("on"),QJsonValue(QJsonValue::Null)}){preferences["unhingedMode"]=bad;doc["preferences"]=preferences;
            const auto error=putgd::Settings::validate(doc,validator);QCOMPARE(error.code,QString("config_invalid"));QCOMPARE(error.details["path"].toString(),QString("/preferences/unhingedMode"));}
        // Recording's encoder and conversion threads: two thirds of the CPUs, bounded; on, all of them.
        QCOMPARE(putgd::cpu::share(12,2,8,false),8);QCOMPARE(putgd::cpu::share(12,2,8,true),12);
        QCOMPARE(putgd::cpu::share(4,2,4,false),2);QCOMPARE(putgd::cpu::share(4,2,4,true),4);
        QCOMPARE(putgd::cpu::share(1,2,4,false),2);QCOMPARE(putgd::cpu::share(1,2,4,true),2);
        // The video poster child: low priority, two threads' CPU time; on, normal priority and every CPU's.
        QCOMPARE(putgd::PosterJob::arguments(9,false),QStringList({"--poster","9"}));QCOMPARE(putgd::PosterJob::arguments(9,true),QStringList({"--poster","9","--all-cores"}));
        QCOMPARE(putgd::PosterJob::niceness(false),10);QCOMPARE(putgd::PosterJob::niceness(true),0);
        QCOMPARE(putgd::PosterJob::cpuSeconds(10000,false,12),21);QCOMPARE(putgd::PosterJob::cpuSeconds(10000,true,12),121);QCOMPARE(putgd::PosterJob::cpuSeconds(10000,true,1),21);
        // History previews in parallel stay within half the free memory.
        constexpr qint64 mib=1024*1024;
        QCOMPARE(putgd::cpu::workersWithin(12,8192*mib,128*mib),12);QCOMPARE(putgd::cpu::workersWithin(12,1024*mib,128*mib),4);
        QCOMPARE(putgd::cpu::workersWithin(12,100*mib,128*mib),1);QCOMPARE(putgd::cpu::workersWithin(12,-1,128*mib),1);
    }
    // #293: no updates object means a daily check on this build's channel.
    void updatePreferencesAreOptionalWithKnownChannels() {
        auto doc=putgd::Settings::developmentTemplate();auto validator=[](const QString&,const QJsonObject&){return putgd::Error{};};
        const auto defaults=putgd::Settings::fromValidated(doc);QVERIFY(defaults.checkForUpdates);QCOMPARE(defaults.updateChannel,QString("build"));
        auto preferences=doc["preferences"].toObject();
        for(const auto& updates:{QJsonObject{},QJsonObject{{"check",false}},QJsonObject{{"channel","nightly"}},QJsonObject{{"check",true},{"channel","stable"}}}){
            preferences["updates"]=updates;doc["preferences"]=preferences;QVERIFY(!putgd::Settings::validate(doc,validator));
        }
        // #344: Settings no longer offers "This build's channel", but "build" stays the stored default:
        // older files keep validating and read as before, with nothing rewritten.
        preferences["updates"]=QJsonObject{{"check",true},{"channel","build"}};doc["preferences"]=preferences;
        QVERIFY(!putgd::Settings::validate(doc,validator));QCOMPARE(putgd::Settings::fromValidated(doc).updateChannel,QString("build"));
        QCOMPARE(putgd::Settings::normalized(doc)["preferences"].toObject()["updates"].toObject()["channel"].toString(),QString("build"));
        preferences["updates"]=QJsonObject{{"check",false},{"channel","nightly"}};doc["preferences"]=preferences;
        const auto chosen=putgd::Settings::fromValidated(doc);QVERIFY(!chosen.checkForUpdates);QCOMPARE(chosen.updateChannel,QString("nightly"));
        for(const auto& invalid:QList<QJsonValue>{QJsonObject{{"check","yes"}},QJsonObject{{"channel","beta"}},QJsonObject{{"channel","Stable"}},QJsonObject{{"interval",1}},QJsonValue(true)}){
            preferences["updates"]=invalid;doc["preferences"]=preferences;QCOMPARE(putgd::Settings::validate(doc,validator).code,QString("config_invalid"));
        }
    }
    // #60: an older config without appearance loads as "system"; the accent and
    // overrides keep their shape but stay at the built-in values until phase 2.
    void appearanceThemeIsOptionalAndCustomColoursAreReserved() {
        auto doc=putgd::Settings::developmentTemplate();auto validator=[](const QString&,const QJsonObject&){return putgd::Error{};};
        QVERIFY(!doc["preferences"].toObject().contains("appearance"));QCOMPARE(putgd::Settings::fromValidated(doc).appearanceTheme,QString("system"));
        auto preferences=doc["preferences"].toObject();
        for(const auto* theme:{"system","dark","light"}){preferences["appearance"]=QJsonObject{{"theme",theme}};doc["preferences"]=preferences;QVERIFY(!putgd::Settings::validate(doc,validator));QCOMPARE(putgd::Settings::fromValidated(doc).appearanceTheme,QString(theme));}
        preferences["appearance"]=QJsonObject{{"theme","light"},{"accent",QJsonValue::Null},{"overrides",QJsonObject{{"dark",QJsonObject{}},{"light",QJsonObject{}}}}};doc["preferences"]=preferences;QVERIFY(!putgd::Settings::validate(doc,validator));
        const QList<QJsonObject> invalid{{},{{"theme","auto"}},{{"theme",true}},{{"theme","dark"},{"accent","#123456"}},{{"theme","dark"},{"overrides",QJsonObject{{"dark",QJsonObject{{"accent","#123456"}}},{"light",QJsonObject{}}}}},
            {{"theme","dark"},{"overrides",QJsonObject{{"dark",QJsonObject{}}}}},{{"theme","dark"},{"colour","red"}}};
        for(const auto& appearance:invalid){preferences["appearance"]=appearance;doc["preferences"]=preferences;const auto error=putgd::Settings::validate(doc,validator);QCOMPARE(error.code,QString("config_invalid"));QCOMPARE(error.details["path"].toString(),QString("/preferences/appearance"));}
        preferences["appearance"]="dark";doc["preferences"]=preferences;QVERIFY(putgd::Settings::validate(doc,validator));
    }
    void captureDefaultFollowsFutureChangesWithoutChangingExplicitExceptions() {
        auto doc=putgd::Settings::developmentTemplate();
        doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","development-s3"},{"publicationMode","private"}};
        auto actions=doc["actions"].toObject();
        for(const auto& name:putgd::Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="default";action["profileId"]=QJsonValue::Null;actions[name]=action;}
        auto clipboard=actions["clipboard"].toObject();clipboard["destination"]="local";actions["clipboard"]=clipboard;doc["actions"]=actions;
        auto validator=[](const QString&,const QJsonObject&){return putgd::Error{};};
        QVERIFY(!putgd::Settings::validate(doc,validator));const auto accepted=putgd::Settings::fromValidated(doc);
        QCOMPARE(accepted.actions["region"].profileId,QString("development-s3"));QCOMPARE(accepted.actions["region"].publicationMode,QString("private"));
        doc["captureDefaults"]=QJsonObject{{"destination","local"},{"profileId",QJsonValue::Null},{"publicationMode","default"}};
        QVERIFY(!putgd::Settings::validate(doc,validator));const auto changed=putgd::Settings::fromValidated(doc);
        for(const auto& name:putgd::Settings::actionNames())QCOMPARE(changed.actions[name].destination,QString("local"));
        QCOMPARE(accepted.actions["region"].destination,QString("upload"));QCOMPARE(changed.document["actions"].toObject()["clipboard"].toObject()["destination"].toString(),QString("local"));
        doc.remove("captureDefaults");QVERIFY(putgd::Settings::validate(doc,validator));
    }

    void randomNameOptionsAreOptionalAndBounded() {
        auto document=putgd::Settings::defaults();
        auto defaults=putgd::Settings::fromValidated(document).randomName;
        QCOMPARE(defaults.style,QString("uuid"));QCOMPARE(defaults.length,12);QVERIFY(defaults.uppercase);QVERIFY(defaults.digits);
        auto naming=document["naming"].toObject();
        naming["randomStyle"]="string";naming["randomLength"]=4;naming["randomUppercase"]=false;naming["randomDigits"]=false;document["naming"]=naming;
        QVERIFY(!putgd::Settings::validate(document));
        const auto chosen=putgd::Settings::fromValidated(document).randomName;
        QCOMPARE(chosen.style,QString("string"));QCOMPARE(chosen.length,4);QVERIFY(!chosen.uppercase);QVERIFY(!chosen.digits);
        const QList<QPair<QString,QJsonValue>> invalid{{"randomStyle","base64"},{"randomLength",3},{"randomLength",65},{"randomLength",8.5},{"randomLength","8"},{"randomUppercase","yes"},{"randomDigits",1}};
        for(const auto& [key,value]:invalid){auto bad=naming;bad[key]=value;document["naming"]=bad;QCOMPARE(putgd::Settings::validate(document).code,QString("config_invalid"));}
    }
    void pendingImageBudgetIsOptionalAndValidated() {
        auto document=putgd::Settings::defaults();
        auto limits=document["limits"].toObject();
        limits["pendingImageBytes"]=67108864.0;
        document["limits"]=limits;
        QVERIFY(!putgd::Settings::validate(document));
        QCOMPARE(putgd::Settings::fromValidated(document).limits.pendingImageBytes,qint64(67108864));
        for (const auto value : QJsonArray{0, -1, "67108864", 1.5, 1099511627777.0}) {
            limits["pendingImageBytes"]=value;document["limits"]=limits;
            QCOMPARE(putgd::Settings::validate(document).code,QString("config_invalid"));
        }
        limits.remove("pendingImageBytes");document["limits"]=limits;
        QVERIFY(!putgd::Settings::validate(document));
        QCOMPARE(putgd::Settings::fromValidated(document).limits.pendingImageBytes,qint64(67108864));
        QCOMPARE(putgd::Settings::fromValidated(document).document["limits"].toObject(),limits);
    }
    void artifactByteLimitsDefaultToAutoAndAcceptNoLimit() {
        constexpr qint64 gib = 1LL << 30;
        using putgd::Settings;
        using putgd::ResourceLimits;
        // "auto" sets no byte limit of put.gd's own on any computer: memory does not
        // grow with file size, and free disk and the destination bound every import.
        auto document = Settings::defaults();
        for (const auto& key : Settings::artifactByteLimitKeys()) QCOMPARE(document["limits"].toObject()[key], QJsonValue("auto"));
        QVERIFY(!Settings::validate(document));
        auto resolved = Settings::fromValidated(document);
        QCOMPARE(resolved.limits.maxFileBytes, ResourceLimits::unlimitedBytes);
        QCOMPARE(resolved.limits.maxBatchBytes, ResourceLimits::unlimitedBytes);
        QCOMPARE(resolved.limits.pendingArtifactBytes, ResourceLimits::unlimitedBytes);
        const auto effective = resolved.effectiveArtifactLimits();
        QCOMPARE(effective.keys(), QStringList({"maxBatchBytes", "maxFileBytes", "pendingArtifactBytes"}));
        for (const auto& key : Settings::artifactByteLimitKeys()) QVERIFY(effective[key].isNull());
        // Null is No limit, a byte count stays fixed, and the old 2 GiB default reads as auto.
        auto limits = document["limits"].toObject();
        limits["maxFileBytes"] = QJsonValue::Null;
        limits["maxBatchBytes"] = 3221225472.0;
        limits["pendingArtifactBytes"] = 2147483648.0;
        document["limits"] = limits;
        QVERIFY(!Settings::validate(document));
        resolved = Settings::fromValidated(document);
        QCOMPARE(resolved.limits.maxFileBytes, ResourceLimits::unlimitedBytes);
        QCOMPARE(resolved.limits.maxBatchBytes, 3 * gib);
        QCOMPARE(resolved.limits.pendingArtifactBytes, ResourceLimits::unlimitedBytes);
        QCOMPARE(resolved.effectiveArtifactLimits()["maxBatchBytes"].toInteger(), 3 * gib);
        QVERIFY(resolved.document["limits"].toObject()["maxFileBytes"].isNull());
        QCOMPARE(resolved.document["limits"].toObject()["pendingArtifactBytes"], QJsonValue("auto"));
        QCOMPARE(resolved.document["limits"].toObject()["maxBatchBytes"].toInteger(), 3 * gib);
        for (const auto& value : {QJsonValue("Auto"), QJsonValue("none"), QJsonValue(0), QJsonValue(-1), QJsonValue(1.5), QJsonValue(1099511627777.0), QJsonValue(true)}) {
            limits["maxFileBytes"] = value;
            document["limits"] = limits;
            const auto error = Settings::validate(document);
            QCOMPARE(error.code, QStringLiteral("config_invalid"));
            QCOMPARE(error.details["path"].toString(), QStringLiteral("/limits/maxFileBytes"));
        }
    }
    void existingConfigWithTheFormerDefaultLoadsAsAuto() {
        QTemporaryDir directory;
        const auto path = directory.filePath("config.json");
        auto legacy = putgd::Settings::defaults();
        auto limits = legacy["limits"].toObject();
        for (const auto& key : putgd::Settings::artifactByteLimitKeys()) limits[key] = 2147483648.0;
        legacy["limits"] = limits;
        replace(path, QJsonDocument(legacy).toJson());
        putgd::SettingsService service(path);
        QVERIFY(!service.reload().error);
        for (const auto& key : putgd::Settings::artifactByteLimitKeys()) QCOMPARE(service.document()["limits"].toObject()[key], QJsonValue("auto"));
        // The next save writes the migrated value.
        QVERIFY(!service.patch({{"retention", QJsonObject{{"recentActivityLimit", 50}}}}, service.metadata()["observedRevision"].toString()).error);
        const auto saved = QJsonDocument::fromJson(read(path)).object();
        QCOMPARE(saved["limits"].toObject()["maxFileBytes"], QJsonValue("auto"));
    }
    // #1618: settings.patch, the CLI and agents write Quick redact's lists as given; the file
    // always holds them trimmed and without repeats, the way the Settings window writes them.
    // #1804: off with card, key and list until chosen; only the seven Quick redact names, each once.
    void sensitiveTextCheckIsOffByDefaultAndTakesOnlyKnownKinds() {
        const auto defaults = putgd::Settings::fromValidated(putgd::SettingsService::defaults());
        QVERIFY(!defaults.sensitiveTextCheck);
        QCOMPARE(defaults.sensitiveTextCategories, (QStringList{"card", "key", "list"}));
        const auto with = [](const QJsonValue& check) {auto doc = putgd::SettingsService::defaults();auto preferences = doc["preferences"].toObject();preferences["sensitiveTextCheck"] = check;doc["preferences"] = preferences;return doc;};
        const auto document = with(QJsonObject{{"enabled", true}, {"categories", QJsonArray{"key", "email"}}});
        const auto refused = putgd::Settings::validate(document);
        QVERIFY2(!refused, qPrintable(refused.message));
        const auto chosen = putgd::Settings::fromValidated(document);
        QVERIFY(chosen.sensitiveTextCheck);QCOMPARE(chosen.sensitiveTextCategories, (QStringList{"email", "key"}));
        for (const auto& wrong : {QJsonValue(true), QJsonValue(QJsonObject{{"enabled", true}}), QJsonValue(QJsonObject{{"enabled", true}, {"categories", QJsonArray{}}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"categories", QJsonArray{"card", "card"}}}), QJsonValue(QJsonObject{{"enabled", true}, {"categories", QJsonArray{"password"}}}),
                                  QJsonValue(QJsonObject{{"enabled", "yes"}, {"categories", QJsonArray{"card"}}})})
            QVERIFY(bool(putgd::Settings::validate(with(wrong))));
    }
    // #1893: capture style is off and absent by default, and takes only its own fields.
    void captureStyleIsOffByDefaultAndTakesOnlyItsFields() {
        const auto defaults = putgd::SettingsService::defaults();
        QVERIFY(!defaults["preferences"].toObject().contains("captureStyle"));
        QVERIFY(!putgd::Settings::fromValidated(defaults).captureStyle.enabled);
        const auto with = [](const QJsonValue& style) {auto doc = putgd::SettingsService::defaults();auto preferences = doc["preferences"].toObject();preferences["captureStyle"] = style;doc["preferences"] = preferences;return doc;};
        const auto document = with(QJsonObject{{"enabled", true}, {"backdrop", QJsonObject{{"kind", "color"}, {"color", "#AABBCC"}}}, {"padding", "large"}, {"corners", false}});
        const auto refused = putgd::Settings::validate(document);
        QVERIFY2(!refused, qPrintable(refused.message));
        const auto chosen = putgd::Settings::fromValidated(document).captureStyle;
        QVERIFY(chosen.enabled);QCOMPARE(chosen.backdrop, QString("color"));QCOMPARE(chosen.color, QString("#aabbcc"));QCOMPARE(chosen.padding, QString("large"));QVERIFY(!chosen.corners);QVERIFY(chosen.shadow);
        // A full object round-trips; enabled alone is a whole style (Graphite).
        QCOMPARE(putgd::CaptureStyle::fromJson(chosen.toJson()), chosen);
        QCOMPARE(putgd::Settings::fromValidated(with(QJsonObject{{"enabled", true}})).captureStyle.presetId(), QString("graphite"));
        for (const auto& wrong : {QJsonValue(true), QJsonValue(QJsonObject{}), QJsonValue(QJsonObject{{"enabled", "yes"}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"padding", "huge"}}), QJsonValue(QJsonObject{{"enabled", true}, {"blur", 3}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"backdrop", QJsonObject{{"kind", "picture"}}}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"backdrop", QJsonObject{{"kind", "picture"}, {"picture", "relative.png"}}}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"backdrop", QJsonObject{{"kind", "color"}, {"color", "red"}}}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"backdrop", QJsonObject{{"kind", "stripes"}}}})})
            QVERIFY(bool(putgd::Settings::validate(with(wrong))));
        // Padding grows with the capture and is clamped; the shadow always ends inside it.
        const auto style = putgd::CaptureStyle::preset("graphite");
        QCOMPARE(style.geometry({300, 80}).padding, 24);QCOMPARE(style.geometry({1920, 1080}).canvas, QSize(2072, 1232));QCOMPARE(style.geometry({3840, 2160}).padding, 151);
        for (const auto& size : {QSize(300, 80), QSize(3840, 2160), QSize(900, 30000)}) {const auto geometry = style.geometry(size);QVERIFY(geometry.offsetY + 3 * geometry.sigma < geometry.padding);}
        // Over the limit, padding steps down a size; nothing fits, nothing is styled.
        QCOMPARE(style.fitted({1920, 1080}, 2072 * 1232 - 1).padding, putgd::CaptureStyle::preset("graphite").geometry({1920, 1080}, 0).padding);
        QVERIFY(!style.fitted({1920, 1080}, 1920 * 1080).valid());
    }
    // #1820: each kind is off, warn or redact; #1804's categories list carries forward with its kinds on warn.
    void sensitiveTextKindsAreOffWarnOrRedactAndTheOldListMeansWarn() {
        const auto with = [](const QJsonValue& check) {auto doc = putgd::SettingsService::defaults();auto preferences = doc["preferences"].toObject();preferences["sensitiveTextCheck"] = check;doc["preferences"] = preferences;return doc;};
        const auto legacy = putgd::Settings::fromValidated(with(QJsonObject{{"enabled", true}, {"categories", QJsonArray{"key", "email"}}}));
        QCOMPARE(legacy.sensitiveTextCategories, (QStringList{"email", "key"}));QVERIFY(legacy.sensitiveTextCover.isEmpty());
        const auto kinds = with(QJsonObject{{"enabled", true}, {"kinds", QJsonObject{{"card", "redact"}, {"key", "warn"}, {"list", "off"}, {"email", "redact"}}}});
        const auto refused = putgd::Settings::validate(kinds);QVERIFY2(!refused, qPrintable(refused.message));
        const auto chosen = putgd::Settings::fromValidated(kinds);
        QCOMPARE(chosen.sensitiveTextCategories, (QStringList{"email", "card", "key"}));QCOMPARE(chosen.sensitiveTextCover, (QStringList{"email", "card"}));
        // A kind kinds doesn't name follows the older list beside it (a patch of one kind keeps the rest).
        const auto patched = putgd::Settings::fromValidated(with(QJsonObject{{"enabled", true}, {"categories", QJsonArray{"key", "phone"}}, {"kinds", QJsonObject{{"card", "redact"}}}}));
        QCOMPARE(patched.sensitiveTextCategories, (QStringList{"phone", "card", "key"}));QCOMPARE(patched.sensitiveTextCover, (QStringList{"card"}));
        // Every kind off is allowed: nothing is checked.
        QVERIFY(!putgd::Settings::validate(with(QJsonObject{{"enabled", true}, {"kinds", QJsonObject{{"card", "off"}, {"key", "off"}, {"list", "off"}}}})));
        for (const auto& wrong : {QJsonValue(QJsonObject{{"enabled", true}, {"kinds", QJsonObject{{"card", "hide"}}}}), QJsonValue(QJsonObject{{"enabled", true}, {"kinds", QJsonObject{{"password", "warn"}}}}),
                                  QJsonValue(QJsonObject{{"enabled", true}, {"kinds", QJsonArray{"card"}}}), QJsonValue(QJsonObject{{"enabled", true}, {"kinds", QJsonObject{}}, {"extra", 1}})})
            QVERIFY(bool(putgd::Settings::validate(with(wrong))));
    }
    void quickRedactListsAreStoredTrimmedAndOnceWhoeverSendsThem() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto patched = service.patch({{"preferences", QJsonObject{{"quickRedactTerms", QJsonArray{"  Project Aurora ", "Project Aurora", "project aurora", "projectalpha", "ProjectAlpha", "d69", "d69 ", "acme"}},
                                                                        {"quickRedactPatterns", QJsonArray{"\\bJIRA-\\d+\\b", "\\bJIRA-\\d+\\b", " \\bJIRA-\\d+\\b"}}}}},
                                          service.metadata()["observedRevision"].toString());
        QVERIFY2(!patched.error, qPrintable(patched.error.message));
        const auto saved = QJsonDocument::fromJson(read(path)).object()["preferences"].toObject();
        // Only exact repeats go: entries that differ in case can match differently (ProjectAlpha also reads as Project Alpha).
        QCOMPARE(saved["quickRedactTerms"].toArray(), (QJsonArray{"Project Aurora", "project aurora", "projectalpha", "ProjectAlpha", "d69", "acme"}));
        // A pattern's spaces are part of it, so only exact repeats go.
        QCOMPARE(saved["quickRedactPatterns"].toArray(), (QJsonArray{"\\bJIRA-\\d+\\b", " \\bJIRA-\\d+\\b"}));
        QCOMPARE(service.snapshot().quickRedactTerms, (QStringList{"Project Aurora", "project aurora", "projectalpha", "ProjectAlpha", "d69", "acme"}));
    }
    // Round 2 (U12): the limits apply to what was sent, before repeats are dropped.
    void quickRedactListLimitsCountRepeatsToo() {
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath("config.json"));
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto many = [](int count, const QString& entry) { QJsonArray list; for (int i = 0; i < count; ++i) list.append(entry); return list; };
        const auto send = [&](const char* key, const QJsonArray& list) { return service.patch({{"preferences", QJsonObject{{key, list}}}}, service.metadata()["observedRevision"].toString()); };
        const auto terms = send("quickRedactTerms", many(201, "same"));
        QCOMPARE(terms.error.code, QStringLiteral("config_invalid"));
        QCOMPARE(terms.error.details["path"].toString(), QStringLiteral("/preferences/quickRedactTerms"));
        const auto patterns = send("quickRedactPatterns", many(51, "\\bsame\\b"));
        QCOMPARE(patterns.error.code, QStringLiteral("config_invalid"));
        QCOMPARE(patterns.error.details["path"].toString(), QStringLiteral("/preferences/quickRedactPatterns"));
        QVERIFY(!QJsonDocument::fromJson(read(dir.filePath("config.json"))).object()["preferences"].toObject().contains("quickRedactTerms"));
        // At the limits they are accepted, and stored once.
        QVERIFY(!send("quickRedactTerms", many(200, "same")).error);
        QVERIFY(!send("quickRedactPatterns", many(50, "\\bsame\\b")).error);
        const auto saved = QJsonDocument::fromJson(read(dir.filePath("config.json"))).object()["preferences"].toObject();
        QCOMPARE(saved["quickRedactTerms"].toArray(), (QJsonArray{"same"}));
        QCOMPARE(saved["quickRedactPatterns"].toArray(), (QJsonArray{"\\bsame\\b"}));
    }
    // CodeRabbit 4613753597: a pattern is never trimmed when it runs, so its length is counted as written.
    void quickRedactPatternLengthCountsThePatternAsWritten() {
        const auto withPattern = [](const QString& pattern) {
            auto document = putgd::Settings::defaults();
            auto preferences = document["preferences"].toObject();
            preferences["quickRedactPatterns"] = QJsonArray{pattern};
            document["preferences"] = preferences;
            return putgd::Settings::validate(document);
        };
        QVERIFY(!withPattern(QString(500, 'x')));
        const auto error = withPattern(QString(500, ' ') + "x");
        QCOMPARE(error.code, QStringLiteral("config_invalid"));
        QCOMPARE(error.details["path"].toString(), QStringLiteral("/preferences/quickRedactPatterns/0"));
        QVERIFY(error.message.startsWith("Pattern 1:"));
    }
    void filenameTemplatesAreOptionalAndLegacyChoicesRemainUnchanged() {
        auto document = putgd::Settings::defaults();
        QCOMPARE(document["naming"].toObject()["mode"].toString(), QString("original"));
        const QJsonObject legacyNaming{{"mode", "generated"}, {"collisionPolicy", "skip"}};
        document["naming"] = legacyNaming;
        QVERIFY(!putgd::Settings::validate(document));
        QCOMPARE(putgd::Settings::fromValidated(document).document["naming"].toObject(), legacyNaming);
        QCOMPARE(putgd::Settings::fromValidated(document).captureTemplate,QString("Screen-Capture-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}"));
        QCOMPARE(putgd::Settings::fromValidated(document).fileTemplate,QString("{name}.{ext}"));
        auto naming = legacyNaming;
        naming["mode"] = "template";
        naming["fileTemplate"] = "{name}-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}-{uuid}.{ext}";
        naming["captureTemplate"] = "Screen-Capture-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}";
        naming["imageTemplate"] = "Image-{uuid}.{ext}";
        naming["textTemplate"] = "Text-{uuid}.{ext}";
        document["naming"] = naming;
        QVERIFY(!putgd::Settings::validate(document));
        QCOMPARE(putgd::Settings::fromValidated(document).document["naming"].toObject(), naming);
        for (const auto& value : QStringList{"{unknown}.png", "{yyyy.png", "../{name}.{ext}", "{name}/x", "{name}\\x", "", ".", ".."}) {
            naming["captureTemplate"] = value;
            document["naming"] = naming;
            QCOMPARE(putgd::Settings::validate(document).code, QString("config_invalid"));
        }
    }
    void asynchronousWritesAndTemplateRemainExplicit() {
        QTemporaryDir dir;putgd::SettingsService service(dir.filePath("config.json"));
        const auto templ=putgd::Settings::developmentTemplate();QVERIFY(!templ["profiles"].toArray().isEmpty());QVERIFY(service.document()["profiles"].toArray().isEmpty());
        bool saved=false;service.saveAsync(putgd::Settings::defaults(),{},[&](putgd::Result result){QVERIFY(result);saved=true;});PUTGD_TRY_VERIFY(saved);const auto revision=service.revision();QVERIFY(!revision.isEmpty());
        bool patched=false;service.patchAsync({{"preferences",QJsonObject{{"notifications",false}}}},revision,[&](putgd::Result result){QVERIFY(result);patched=true;});PUTGD_TRY_VERIFY(patched);QVERIFY(!service.snapshot().notifications);
        bool conflict=false;service.patchAsync({},revision,[&](putgd::Result result){QCOMPARE(result.error.code,QString("config_conflict"));conflict=true;});PUTGD_TRY_VERIFY(conflict);QVERIFY(!service.snapshot().notifications);
        bool rejected=false;service.saveAsync(templ,service.revision(),[&](putgd::Result result){QCOMPARE(result.error.code,QString("config_invalid"));rejected=true;});PUTGD_TRY_VERIFY(rejected);QVERIFY(service.document()["profiles"].toArray().isEmpty());
    }
    void freshStartupDoesNotSelectDevelopmentDestination() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("config.json"));
        putgd::SettingsService service(path);
        QVERIFY(service.revision().isEmpty());
        QVERIFY(!QFile::exists(path));
        QVERIFY(service.document()[QStringLiteral("profiles")].toArray().isEmpty());
        QVERIFY(service.document()[QStringLiteral("actions")].toObject()[QStringLiteral("region")]
                    .toObject()[QStringLiteral("profileId")].isNull());
    }
    void atomicSaveAndConflict() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("config.json"));
        putgd::SettingsService service(path);
        auto doc = putgd::SettingsService::defaults();
        QVERIFY(service.save(doc, QString{}));
        const auto first = service.revision();
        QVERIFY(!first.isEmpty());
        auto preferences = doc[QStringLiteral("preferences")].toObject();
        preferences[QStringLiteral("notifications")] = false;
        doc[QStringLiteral("preferences")] = preferences;
        QVERIFY(service.save(doc, first));
        QVERIFY(service.revision() != first);
        const auto bytes = read(path);
        const auto result = service.save(putgd::SettingsService::defaults(), first);
        QCOMPARE(result.error.code, QStringLiteral("config_conflict"));
        QCOMPARE(read(path), bytes);
#ifdef Q_OS_UNIX
        const auto permissions = QFile::permissions(path);
        QVERIFY(!(permissions & (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther | QFile::WriteOther)));
#endif
    }
    void invalidEditRetainsAcceptedSettingsAndBadFile() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("config.json"));
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto revision = service.revision();
        const auto accepted = service.document();
        const QByteArray invalid("{broken");
        replace(path, invalid);
        QVERIFY(!service.reload());
        QCOMPARE(service.revision(), revision);
        QCOMPARE(service.document(), accepted);
        QCOMPARE(read(path), invalid);
        QVERIFY(!service.metadata()[QStringLiteral("validation")].toObject()[QStringLiteral("ok")].toBool());
    }
    // #2803: a save that replaces a file put.gd can't load keeps that file's exact bytes first.
    void anUnreadableFileIsKeptBeforeASaveReplacesIt_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("broken JSON") << QByteArray("{\"profiles\": [\"mine\"");
        auto newer = putgd::SettingsService::defaults();
        auto actions = newer["actions"].toObject();
        actions["fromanewerversion"] = QJsonObject{{"shortcut", ""}};
        newer["actions"] = actions;
        QTest::newRow("newer version") << QJsonDocument(newer).toJson();
        auto invalid = putgd::SettingsService::defaults();
        auto retention = invalid["retention"].toObject();
        retention["recentActivityLimit"] = "many";
        invalid["retention"] = retention;
        QTest::newRow("failed validation") << QJsonDocument(invalid).toJson();
    }
    void anUnreadableFileIsKeptBeforeASaveReplacesIt() {
        QFETCH(QByteArray, bytes);
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        replace(path, bytes);
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther));
        putgd::SettingsService service(path);
        const auto observed = [&] { return service.metadata()["observedRevision"].toString(); };
        const QJsonObject change{{"preferences", QJsonObject{{"notifications", false}}}};
        // A refused save copies nothing.
        QCOMPARE(service.patch(change, "stale").error.code, QString("config_conflict"));
        QVERIFY(unreadableCopies(dir.path()).isEmpty());
        QVERIFY(service.patch(change, observed()));
        QVERIFY(!service.snapshot().notifications);
        QVERIFY(service.metadata()["validation"].toObject()["ok"].toBool());
        const auto copies = unreadableCopies(dir.path());
        QCOMPARE(copies.size(), 1);
        const auto copy = dir.filePath(copies.first());
        QCOMPARE(read(copy), bytes);
        QVERIFY(!(QFile::permissions(copy) & (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther | QFile::WriteOther)));
        QCOMPARE(service.metadata()["unreadableCopy"].toString(), copy);
        // A readable file is replaced without a copy, and the same unreadable one isn't copied twice.
        QVERIFY(service.patch({{"preferences", QJsonObject{{"notifications", true}}}}, service.revision()));
        replace(path, bytes);
        QVERIFY(!service.reload());
        QVERIFY(service.patch(change, observed()));
        QCOMPARE(unreadableCopies(dir.path()), copies);
    }
    void onlyTheNewestUnreadableCopiesStay() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        // Names of the user's own are never counted or removed.
        const QStringList own{"config.unreadable-2026-12-20.json", "config.unreadable-20261220-120000-000-keep.json"};
        for (const auto& name : own) replace(dir.filePath(name), "mine");
        putgd::SettingsService service(path);
        const auto saveOver = [&](int i) {
            replace(path, "{broken " + QByteArray::number(i));
            service.reload();
            return service.save(putgd::SettingsService::defaults(), service.metadata()["observedRevision"].toString()).error;
        };
        const auto kept = [&] {
            QList<QByteArray> result;
            for (const auto& name : unreadableCopies(dir.path())) if (!own.contains(name)) result.append(read(dir.filePath(name)));
            return result;
        };
        for (int i = 0; i < 7; ++i) QVERIFY(!saveOver(i));
        QCOMPARE(kept(), (QList<QByteArray>{"{broken 2", "{broken 3", "{broken 4", "{broken 5", "{broken 6"}));
        // A copy used again is the newest one, so the next save removes another; also when the
        // clock went back since the others were made.
        const auto later = QDateTime::currentDateTimeUtc().addDays(1);
        for (const auto& name : unreadableCopies(dir.path())) {
            QFile copy(dir.filePath(name));
            QVERIFY(copy.open(QIODevice::ReadOnly) && copy.setFileTime(later, QFileDevice::FileModificationTime));
        }
        QVERIFY(!saveOver(2));
        QVERIFY(!saveOver(7));
        QCOMPARE(kept(), (QList<QByteArray>{"{broken 2", "{broken 4", "{broken 5", "{broken 6", "{broken 7"}));
#ifdef Q_OS_UNIX
        // A save that fails after the copy removes none: the copy fits under the limit, the settings don't.
        {
            FileSizeLimit limit(1024);
            QVERIFY(limit.set);
            QCOMPARE(saveOver(8).code, QString("config_unwritable"));
        }
        QCOMPARE(read(path), QByteArray("{broken 8"));
        QCOMPARE(kept().size(), 6);
#endif
        for (const auto& name : own) QCOMPARE(read(dir.filePath(name)), QByteArray("mine"));
    }
#ifdef Q_OS_UNIX
    // Qt 6.4 buffers a small write and forgets when it fails on commit; a large one skips the buffer.
    void aFailedCopyLeavesTheUnreadableFile_data() {
        QTest::addColumn<int>("size");
        QTest::newRow("buffered") << 8 * 1024;
        QTest::newRow("unbuffered") << 512 * 1024;
    }
    void aFailedCopyLeavesTheUnreadableFile() {
        QFETCH(int, size);
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        const auto bytes = "{broken" + QByteArray(size, ' ');
        replace(path, bytes);
        putgd::SettingsService service(path);
        {
            FileSizeLimit limit(size / 2);
            QVERIFY(limit.set);
            QCOMPARE(service.save(putgd::SettingsService::defaults(), service.metadata()["observedRevision"].toString()).error.code, QString("config_copy_failed"));
        }
        QCOMPARE(read(path), bytes);
        QVERIFY(unreadableCopies(dir.path()).isEmpty());
        QVERIFY(!service.metadata().contains("unreadableCopy"));
    }
#endif
    // #2803: 26.1216.8716 refuses a file with a key it doesn't know. These are the names it knows;
    // never add to them. Someone who never set a link shortener keeps a file it can load.
    void aFileWithoutShortenersLoadsIn8716() {
        const QStringList root{"actions", "archive", "captureDefaults", "limits", "naming", "preferences", "profiles", "retention", "schemaVersion"};
        const QStringList actions{"album", "albumimages", "clipboard", "copyimage", "desktop", "edit", "monitor", "record", "region",
            "regionencrypted", "repeat", "scroll", "scrolledit", "text", "uploadencrypted", "uploadfiles", "window"};
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath("config.json"));
        auto doc = putgd::SettingsService::defaults();
        QVERIFY(doc["actions"].toObject().contains("shorten"));
        doc["shorteners"] = QJsonArray{};
        doc["clipboardShortener"] = QJsonValue::Null;
        // A file 26.1220.8990 already wrote with them still loads.
        replace(service.path(), QJsonDocument(doc).toJson());
        QVERIFY(service.reload());
        const auto accepted = service.document();
        QVERIFY(service.patch({{"preferences", QJsonObject{{"updates", QJsonObject{{"channel", "stable"}}}}}}, service.revision()));
        const auto saved = QJsonDocument::fromJson(read(service.path())).object();
        for (const auto& key : saved.keys()) QVERIFY2(root.contains(key), qPrintable(key));
        for (const auto& key : saved["actions"].toObject().keys()) QVERIFY2(actions.contains(key), qPrintable(key));
        // Nothing the user sees changed: every action is still there, unassigned.
        QCOMPARE(service.document()["actions"], accepted["actions"]);
        for (const auto& name : putgd::Settings::shortcutOrder()) QVERIFY2(service.snapshot().actions.contains(name), qPrintable(name));
        // Every cleared hotkey stays cleared, also for an action whose default has one.
        QJsonObject cleared;
        for (const auto& name : putgd::Settings::shortcutOrder()) cleared[name] = QJsonObject{{"shortcut", ""}};
        QVERIFY(service.patch({{"actions", cleared}}, service.revision()));
        const auto reopened = putgd::SettingsService(service.path()).snapshot().actions;
        for (const auto& name : putgd::Settings::shortcutOrder()) QVERIFY2(reopened[name].shortcut.isEmpty(), qPrintable(name));
        // A hotkey the user sets is written, and clearing it removes the action again.
        const auto shorten = [&](const char* key) { return service.patch({{"actions", QJsonObject{{"shorten", QJsonObject{{"shortcut", key}}}}}}, service.revision()); };
        const auto written = [&] { return QJsonDocument::fromJson(read(service.path())).object()["actions"].toObject().contains("shorten"); };
        QVERIFY(shorten("Ctrl+Alt+S"));
        QVERIFY(written());
        QCOMPARE(service.snapshot().actions["shorten"].shortcut, QString("Ctrl+Alt+S"));
        QVERIFY(shorten(""));
        QVERIFY(!written());
    }
    void repeatedExternalReplacementsAreAccepted() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("config.json"));
        putgd::SettingsService service(path);
        auto doc = putgd::SettingsService::defaults();
        QVERIFY(service.save(doc, QString{}));
        for (int i = 0; i < 3; ++i) {
            const auto prior = service.revision();
            auto preferences = doc[QStringLiteral("preferences")].toObject();
            preferences[QStringLiteral("notifications")] = (i % 2 == 1);
            doc[QStringLiteral("preferences")] = preferences;
            replace(path, QJsonDocument(doc).toJson());
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(service.revision() != prior, 4000);
            QCOMPARE(service.document(), doc);
        }
    }
    void strictValidation() {
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath(QStringLiteral("config.json")));
        auto doc = putgd::SettingsService::defaults();
        doc[QStringLiteral("schemaVersion")] = 99;
        QCOMPARE(service.save(doc, QString{}).error.code, QStringLiteral("config_invalid"));
        doc = putgd::SettingsService::defaults();
        doc[QStringLiteral("accessKey")] = QStringLiteral("synthetic-secret");
        auto result = service.save(doc, QString{});
        QCOMPARE(result.error.code, QStringLiteral("config_invalid"));
        QVERIFY(!result.error.message.contains(QStringLiteral("synthetic-secret")));
        doc = putgd::SettingsService::defaults();
        auto actions = doc[QStringLiteral("actions")].toObject();
        auto region = actions[QStringLiteral("region")].toObject();
        region[QStringLiteral("profileId")] = QStringLiteral("missing-profile");
        actions[QStringLiteral("region")] = region;
        doc[QStringLiteral("actions")] = actions;
        QCOMPARE(service.save(doc, QString{}).error.code, QStringLiteral("config_invalid"));
        QVERIFY(!QFile::exists(service.path()));
    }
    void patchCanClearOptionalFolderOverride() {
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath(QStringLiteral("config.json")));
        auto doc = putgd::SettingsService::defaults();
        auto archive = doc[QStringLiteral("archive")].toObject();
        auto folders = archive[QStringLiteral("folders")].toObject();
        folders[QStringLiteral("images")] = dir.filePath(QStringLiteral("image-copies"));
        archive[QStringLiteral("folders")] = folders;
        doc[QStringLiteral("archive")] = archive;
        QVERIFY(service.save(doc, QString{}));
        QVERIFY(service.patch({{"archive", QJsonObject{{"folders", QJsonObject{{"images", QJsonValue::Null}}}}}}, service.revision()));
        QVERIFY(service.document()["archive"].toObject()["folders"].toObject()["images"].isNull());
        QCOMPARE(service.document()["archive"].toObject()["root"], archive["root"]);
    }
    void lockContentionDoesNotOverwrite() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto bytes = read(path);
        QLockFile lock(path + ".lock");
        QVERIFY(lock.tryLock());
        QCOMPARE(service.save(putgd::SettingsService::defaults(), service.revision()).error.code, QStringLiteral("config_busy"));
        QCOMPARE(read(path), bytes);
    }
    void missingAndOversizedFilesPreserveAcceptedState() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto revision = service.revision();
        const auto accepted = service.document();
        QVERIFY(QFile::remove(path));
        QCOMPARE(service.reload().error.code, QStringLiteral("config_missing"));
        QCOMPARE(service.revision(), revision);
        QCOMPARE(service.document(), accepted);
        const QByteArray excessive(1024 * 1024 + 1, ' ');
        replace(path, excessive);
        QCOMPARE(service.reload().error.code, QStringLiteral("config_too_large"));
        QCOMPARE(service.document(), accepted);
        QCOMPARE(read(path), excessive);
    }
    void fallbackDiscoversNewParentDirectory() {
        QTemporaryDir dir;
        const auto parent = dir.filePath("new-parent");
        const auto path = parent + "/config.json";
        putgd::SettingsService service(path);
        QVERIFY(!service.metadata()["watching"].toBool());
        QVERIFY(QDir().mkpath(parent));
        const auto doc = putgd::SettingsService::defaults();
        replace(path, QJsonDocument(doc).toJson());
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(!service.revision().isEmpty(), 5000);
        QCOMPARE(service.document(), doc);
        QVERIFY(service.metadata()["watching"].toBool());
    }
    // With no configuration folder to watch, the 2 s fallback rescans; an unchanged
    // rescan must not report a status change, or every open view reloads (#234).
    void unchangedRescansStaySilent() {
        QTemporaryDir dir;
        const auto parent = dir.filePath("not-yet-created");
        putgd::SettingsService service(parent + "/config.json");
        QSignalSpy status(&service, &putgd::SettingsService::statusChanged);
        QVERIFY(!service.metadata()["watching"].toBool());
        putgd::test::settle(4500);
        PUTGD_TRY_COMPARE(status.count(), 0);
        QCOMPARE(service.reload().error.code, QStringLiteral("config_missing"));
        PUTGD_TRY_COMPARE(status.count(), 0);
        // A real change still reports: the folder and file appear.
        QVERIFY(QDir().mkpath(parent));
        replace(parent + "/config.json", QJsonDocument(putgd::SettingsService::defaults()).toJson());
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(status.count() >= 1, 5000);
        const auto settled = status.count();
        QVERIFY(service.metadata()["watching"].toBool());
        putgd::test::settle(500);
        PUTGD_TRY_COMPARE(status.count(), settled);
        // So does a rejected edit, once, and its repair.
        replace(parent + "/config.json", "{");
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(service.metadata()["validation"].toObject()["ok"].toBool(), false, 5000);
        QCOMPARE(status.count(), settled + 1);
        QCOMPARE(service.reload().error.code, QStringLiteral("config_invalid"));
        QCOMPARE(status.count(), settled + 1);
    }
    void ownWritesDoNotCauseRepeatedAcceptance() {
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath("config.json"));
        QSignalSpy accepted(&service, &putgd::SettingsService::accepted);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        QCOMPARE(accepted.count(), 1);
        putgd::test::settle(250);
        PUTGD_TRY_COMPARE(accepted.count(), 1);
    }
    void malformedTypesAndIncompleteActionsAreRejected() {
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath("config.json"));
        auto doc = putgd::SettingsService::defaults();
        auto limits = doc["limits"].toObject();
        limits["maxFiles"] = QStringLiteral("100");
        doc["limits"] = limits;
        QCOMPARE(service.save(doc, QString{}).error.code, QStringLiteral("config_invalid"));
        doc = putgd::SettingsService::defaults();
        auto actions = doc["actions"].toObject();
        actions.remove("clipboard");
        doc["actions"] = actions;
        QCOMPARE(service.save(doc, QString{}).error.code, QStringLiteral("config_invalid"));
    }
#ifdef Q_OS_UNIX
    void unwritableParentIsReportedWithoutChangingFile() {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        putgd::SettingsService service(path);
        QVERIFY(service.save(putgd::SettingsService::defaults(), QString{}));
        const auto bytes = read(path);
        const auto originalPermissions = QFile::permissions(dir.path());
        QVERIFY(QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::ExeOwner));
        const auto result = service.save(putgd::SettingsService::defaults(), service.revision());
        const auto unchanged = read(path);
        QVERIFY(QFile::setPermissions(dir.path(), originalPermissions));
        QCOMPARE(result.error.code, QStringLiteral("config_unwritable"));
        QCOMPARE(unchanged, bytes);
    }
#endif
    void recordingProjectionFollowsRegionExceptionsAndPreservesTheDocument() {
        auto document = putgd::Settings::developmentTemplate();
        document["captureDefaults"] = QJsonObject{{"destination", "upload"}, {"profileId", "development-s3"}, {"publicationMode", "share"}};
        auto actions = document["actions"].toObject();
        auto region = actions["region"].toObject();
        region["destination"] = "local"; region["profileId"] = QJsonValue::Null; region["publicationMode"] = "private";
        actions["region"] = region; actions["record"] = QJsonObject{{"shortcut", "Ctrl+Shift+9"}};
        document["actions"] = actions;
        const auto original = document;
        auto effective = putgd::Settings::effectiveAction(document, "record");
        QCOMPARE(effective["destination"].toString(), QString("local"));
        QCOMPARE(effective["publicationMode"].toString(), QString("private"));
        QCOMPARE(effective["shortcut"].toString(), QString("Ctrl+Shift+9"));
        QCOMPARE(document, original);
        actions["record"] = QJsonObject{{"destination", "upload"}, {"profileId", "development-s3"}, {"publicationMode", "share"}, {"shortcut", "Ctrl+Shift+9"}};
        document["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(document, [](const QString&, const QJsonObject&){ return putgd::Error{}; }));
        effective = putgd::Settings::effectiveAction(document, "record");
        QCOMPARE(effective, actions["record"].toObject());
        QCOMPARE(putgd::Settings::fromValidated(document).actions["region"].destination, QString("local"));
        QCOMPARE(putgd::Settings::fromValidated(document).actions["record"].destination, QString("upload"));
    }
    void absentRecordActionInheritsTheRegionRouteWithoutAShortcut() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        auto region = actions["region"].toObject();
        region["destination"] = "local";
        actions["region"] = region;
        actions.remove("edit");
        actions.remove("record");
        document["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(document));
        const auto normalized = putgd::Settings::normalized(document);
        const auto edit = normalized["actions"].toObject()["edit"].toObject();
        QCOMPARE(edit["destination"].toString(), QStringLiteral("local"));
        QVERIFY(edit["shortcut"].toString().isEmpty());
        // Record stays a shortcut-only entry so it keeps following the region route.
        const auto record = normalized["actions"].toObject()["record"].toObject();
        QCOMPARE(record.keys(), QStringList{"shortcut"});
        QVERIFY(!putgd::Settings::validate(normalized));
        const auto settings = putgd::Settings::fromValidated(document);
        QCOMPARE(settings.actions.value("record").destination, QStringLiteral("local"));
        QVERIFY(settings.actions.value("record").shortcut.isEmpty());
        QVERIFY(putgd::Settings::invocableActionNames().contains(QStringLiteral("record")));
        // A document that binds the recording key keeps it; it never inherits the region key.
        auto bound = normalized;
        auto boundActions = bound["actions"].toObject();
        auto keyed = boundActions["record"].toObject();
        keyed["shortcut"] = "Ctrl+Shift+9";
        boundActions["record"] = keyed;
        bound["actions"] = boundActions;
        QVERIFY(!putgd::Settings::validate(bound));
        QCOMPARE(putgd::Settings::fromValidated(bound).actions.value("record").shortcut, QStringLiteral("Ctrl+Shift+9"));
        QCOMPARE(putgd::Settings::fromValidated(bound).actions.value("region").shortcut, QStringLiteral("Ctrl+Shift+1"));
    }
    // Capture monitor and Repeat last region (#1363) came after schema 1 shipped:
    // an older document's monitor captures go where its desktop captures go, and a
    // repeat where its region captures go, never to a default upload.
    void absentMonitorAndRepeatKeepTheirCapturesRoutes() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        auto desktop = actions["desktop"].toObject();
        desktop["destination"] = "local";
        actions["desktop"] = desktop;
        actions.remove("monitor");
        actions.remove("repeat");
        document["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(document));
        const auto normalized = putgd::Settings::normalized(document);
        const auto monitor = normalized["actions"].toObject()["monitor"].toObject();
        QCOMPARE(monitor["destination"].toString(), QStringLiteral("local"));
        QVERIFY(monitor["shortcut"].toString().isEmpty());
        QCOMPARE(normalized["actions"].toObject()["repeat"].toObject().keys(), QStringList{"shortcut"});
        const auto settings = putgd::Settings::fromValidated(document);
        QCOMPARE(settings.actions.value("monitor").destination, QStringLiteral("local"));
        // Repeat always follows the region route and only its key is its own.
        QCOMPARE(settings.actions.value("repeat").destination, settings.actions.value("region").destination);
    }
    // A configuration written before Copy image existed (#2178) has no copyimage
    // action. It must still load, and the new entry takes a hotkey and nothing else.
    void configurationFromBeforeCopyImageStillLoads() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        actions.remove("copyimage");
        document["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(document));
        const auto normalized = putgd::Settings::normalized(document);
        QCOMPARE(normalized["actions"].toObject()["copyimage"].toObject(), (QJsonObject{{"shortcut", QString{}}}));
        const auto settings = putgd::Settings::fromValidated(normalized);
        QVERIFY(settings.actions.contains("copyimage"));
        QVERIFY(settings.actions.value("copyimage").destination.isEmpty());
        auto routed = normalized;
        actions = routed["actions"].toObject();
        actions["copyimage"] = actions["region"];
        routed["actions"] = actions;
        QCOMPARE(putgd::Settings::validate(routed).details["path"].toString(), QStringLiteral("/actions/copyimage"));
    }
    // A configuration written before Copy text existed (#1428) has no text action
    // and no languages preference. It must still load, with its routes as they
    // were; a refusal here would stop the resident starting after an update.
    void configurationFromBeforeCopyTextStillLoads() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        actions.remove("text");
        document["actions"] = actions;
        QVERIFY(!document["preferences"].toObject().contains("textRecognitionLanguages"));
        QVERIFY(!putgd::Settings::validate(document));
        const auto normalized = putgd::Settings::normalized(document);
        QCOMPARE(normalized["actions"].toObject()["text"].toObject(), (QJsonObject{{"shortcut", QString{}}}));
        QVERIFY(!putgd::Settings::validate(normalized));
        const auto settings = putgd::Settings::fromValidated(document);
        QVERIFY(settings.actions.value("text").shortcut.isEmpty());
        QVERIFY(settings.actions.value("text").destination.isEmpty());
        QVERIFY(settings.textRecognitionLanguages.isEmpty());
        QCOMPARE(settings.actions.value("region").destination, putgd::Settings::fromValidated(putgd::Settings::defaults()).actions.value("region").destination);
        // What the new build writes is a hotkey and nothing else, and language identifiers only.
        auto routed = normalized;
        actions = routed["actions"].toObject();
        actions["text"] = actions["region"];
        routed["actions"] = actions;
        QCOMPARE(putgd::Settings::validate(routed).details["path"].toString(), QStringLiteral("/actions/text"));
        const auto withLanguages = [&](const QJsonValue& languages) {
            auto changed = normalized;
            auto preferences = changed["preferences"].toObject();
            preferences["textRecognitionLanguages"] = languages;
            changed["preferences"] = preferences;
            return changed;
        };
        QVERIFY(!putgd::Settings::validate(withLanguages(QJsonArray{"deu", "eng", "chi_sim"})));
        QCOMPARE(putgd::Settings::fromValidated(withLanguages(QJsonArray{"deu", "eng"})).textRecognitionLanguages, (QStringList{"deu", "eng"}));
        for (const auto& refused : {QJsonValue(QJsonArray{}), QJsonValue(QJsonArray{"eng", "eng"}), QJsonValue(QJsonArray{"../eng"}), QJsonValue(QJsonArray{"eng", "deu", "fra", "spa"}), QJsonValue("eng")})
            QCOMPARE(putgd::Settings::validate(withLanguages(refused)).details["path"].toString(), QStringLiteral("/preferences/textRecognitionLanguages"));
    }
    // #2183: a configuration from before Capture scrolling region & edit still loads; the new key follows the
    // edit route (a local-only edit route keeps it local) and takes nothing but a hotkey.
    void editScrollingRegionFollowsTheEditRoute() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        actions.remove("scrolledit");
        auto edit = actions["edit"].toObject();edit["destination"] = "local";actions["edit"] = edit;
        document["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(document));
        const auto normalized = putgd::Settings::normalized(document);
        QCOMPARE(normalized["actions"].toObject()["scrolledit"].toObject(), (QJsonObject{{"shortcut", QString{}}}));
        auto keyed = normalized;actions = keyed["actions"].toObject();actions["scrolledit"] = QJsonObject{{"shortcut", "Ctrl+Alt+E"}};keyed["actions"] = actions;
        QVERIFY(!putgd::Settings::validate(keyed));
        const auto settings = putgd::Settings::fromValidated(keyed);
        QCOMPARE(settings.actions.value("scrolledit").destination, QStringLiteral("local"));
        QCOMPARE(settings.actions.value("scrolledit").shortcut, QStringLiteral("Ctrl+Alt+E"));
        QVERIFY(putgd::Settings::invocableActionNames().contains("scrolledit"));
        actions["scrolledit"] = actions["region"];keyed["actions"] = actions;
        QCOMPARE(putgd::Settings::validate(keyed).details["path"].toString(), QStringLiteral("/actions/scrolledit"));
    }
    // #1618: Quick redact's saved words and regular expressions are optional
    // arrays under preferences, absent by default.
    void quickRedactListDefaultsAndRoundTrip() {
        const auto defaults = putgd::Settings::defaults();
        QVERIFY(!defaults["preferences"].toObject().contains("quickRedactTerms"));
        QVERIFY(!defaults["preferences"].toObject().contains("quickRedactPatterns"));
        QVERIFY(!putgd::Settings::validate(defaults));
        const auto none = putgd::Settings::fromValidated(defaults);
        QVERIFY(none.quickRedactTerms.isEmpty());
        QVERIFY(none.quickRedactPatterns.isEmpty());
        auto document = defaults;
        auto preferences = document["preferences"].toObject();
        // Terms are trimmed and each exact repeat is dropped, in the order written; a different case is a different entry.
        preferences["quickRedactTerms"] = QJsonArray{"Project Aurora", "  acme.corp  ", "Project Aurora ", "PROJECT aurora", "d69"};
        preferences["quickRedactPatterns"] = QJsonArray{"\\bJIRA-\\d+\\b", "(?i)\\b[a-z0-9-]+\\.corp\\.example\\b"};
        document["preferences"] = preferences;
        QVERIFY(!putgd::Settings::validate(document));
        const auto settings = putgd::Settings::fromValidated(document);
        QCOMPARE(settings.quickRedactTerms, (QStringList{"Project Aurora", "acme.corp", "PROJECT aurora", "d69"}));
        QCOMPARE(settings.quickRedactPatterns, (QStringList{"\\bJIRA-\\d+\\b", "(?i)\\b[a-z0-9-]+\\.corp\\.example\\b"}));
        QVERIFY(!putgd::Settings::validate(putgd::Settings::normalized(document)));
    }
    void quickRedactListLimitsAndErrors() {
        const auto withPreference = [](const char* key, const QJsonValue& value) {
            auto document = putgd::Settings::defaults();
            auto preferences = document["preferences"].toObject();
            preferences[key] = value;
            document["preferences"] = preferences;
            return document;
        };
        const auto repeated = [](int count, const QString& entry) {
            QJsonArray array;
            for (int i = 0; i < count; ++i) array.append(entry + QString::number(i));
            return array;
        };
        // The limits: 200 words of 1 to 100 characters, 50 patterns of up to 500.
        QVERIFY(!putgd::Settings::validate(withPreference("quickRedactTerms", repeated(200, "w"))));
        QVERIFY(!putgd::Settings::validate(withPreference("quickRedactTerms", QJsonArray{QString(100, 'a')})));
        QVERIFY(!putgd::Settings::validate(withPreference("quickRedactPatterns", repeated(50, "x"))));
        QVERIFY(!putgd::Settings::validate(withPreference("quickRedactPatterns", QJsonArray{QString(500, 'a')})));
        const auto refuse = [&](const char* key, const QJsonValue& value, const QString& path) {
            const auto error = putgd::Settings::validate(withPreference(key, value));
            QTest::qVerify(static_cast<bool>(error), "refused", qPrintable(path), __FILE__, __LINE__);
            QTest::qCompare(error.code, QStringLiteral("config_invalid"), "error.code", "config_invalid", __FILE__, __LINE__);
            QTest::qCompare(error.details["path"].toString(), path, "path", "expected", __FILE__, __LINE__);
            return error;
        };
        refuse("quickRedactTerms", repeated(201, "w"), "/preferences/quickRedactTerms");
        refuse("quickRedactTerms", QJsonValue("word"), "/preferences/quickRedactTerms");
        refuse("quickRedactTerms", QJsonArray{3}, "/preferences/quickRedactTerms");
        refuse("quickRedactPatterns", repeated(51, "x"), "/preferences/quickRedactPatterns");
        refuse("quickRedactPatterns", QJsonValue(true), "/preferences/quickRedactPatterns");
        // A bad entry is named by its position, and its text is in no error.
        const QString secret = QStringLiteral("Synthetic-Hostname-Not-Real");
        for (const auto& bad : {QString(), QString("   "), QString(101, 'a'), secret + "\nsecond line", secret + "\rsecond line"}) {
            const auto error = refuse("quickRedactTerms", QJsonArray{"fine", bad}, "/preferences/quickRedactTerms/1");
            QVERIFY(error.message.startsWith("Word 2:"));
            QVERIFY(!error.message.contains(secret));
            QVERIFY(!QJsonDocument(error.details).toJson().contains(secret.toUtf8()));
        }
        refuse("quickRedactPatterns", QJsonArray{QString(501, 'a')}, "/preferences/quickRedactPatterns/0");
        refuse("quickRedactPatterns", QJsonArray{"ok", QString()}, "/preferences/quickRedactPatterns/1");
    }
    // A pattern that does not compile or matches empty text is refused by its position.
    void quickRedactInvalidPatternsAreRefusedWithoutTheirText() {
        const QString secret = QStringLiteral("(Synthetic-Pattern-Not-Real");
        for (const auto& bad : {QString("("), QString("[a-"), secret, QString("a*"), QString("^"), QString("(?:)")}) {
            auto document = putgd::Settings::defaults();
            auto preferences = document["preferences"].toObject();
            preferences["quickRedactPatterns"] = QJsonArray{"\\bJIRA-\\d+\\b", bad};
            document["preferences"] = preferences;
            const auto error = putgd::Settings::validate(document);
            QVERIFY2(error, qPrintable(bad));
            QCOMPARE(error.details["path"].toString(), QStringLiteral("/preferences/quickRedactPatterns/1"));
            QVERIFY(error.message.startsWith("Pattern 2:"));
            QVERIFY(!error.message.contains("Synthetic-Pattern"));
            QVERIFY(!QJsonDocument(error.details).toJson().contains("Synthetic-Pattern"));
        }
    }
    // validate() once read each action through a reference into a destroyed
    // temporary object, and the Debian 13 resident crashed saving this document
    // on its worker thread. Debug builds read the dead object by luck, so
    // json_ref_lifetime_contract rejects that source pattern itself.
    void localActionsAndRecordEntriesValidateOnTheWorkerThread() {
        auto document = putgd::Settings::defaults();
        auto actions = document["actions"].toObject();
        for (const auto& name : putgd::Settings::actionNames()) {
            auto action = actions[name].toObject();
            action["destination"] = "local";
            actions[name] = action;
        }
        document["actions"] = actions;
        document["captureDefaults"] = QJsonObject{{"destination", "local"}, {"profileId", QJsonValue::Null}, {"publicationMode", "default"}};
        auto archive = document["archive"].toObject();
        archive["keepUploads"] = true;
        document["archive"] = archive;
        QTemporaryDir dir;
        putgd::SettingsService service(dir.filePath("config.json"));
        bool saved = false;
        service.saveAsync(document, {}, [&](putgd::Result result) { QVERIFY(result); saved = true; });
        PUTGD_TRY_VERIFY(saved);
        QCOMPARE(service.snapshot().actions.value("record").destination, QStringLiteral("local"));
        auto withRecord = [&](const QJsonValue& record) {
            auto candidate = document;
            auto routes = candidate["actions"].toObject();
            routes["record"] = record;
            candidate["actions"] = routes;
            return putgd::Settings::validate(candidate);
        };
        QVERIFY(!withRecord(QJsonObject{{"shortcut", "Ctrl+Shift+7"}}));
        QVERIFY(!withRecord(QJsonObject{{"destination", "default"}, {"profileId", QJsonValue::Null}, {"shortcut", ""}}));
        QVERIFY(!withRecord(QJsonObject{{"destination", "upload"}, {"profileId", QJsonValue::Null}, {"shortcut", ""}, {"publicationMode", "private"}}));
        for (const auto& invalid : {QJsonValue("local"), QJsonValue(QJsonObject{{"shortcut", 7}}),
                 QJsonValue(QJsonObject{{"destination", "local"}, {"shortcut", ""}}),
                 QJsonValue(QJsonObject{{"destination", "default"}, {"profileId", "missing"}, {"shortcut", ""}})}) {
            const auto error = withRecord(invalid);
            QCOMPARE(error.code, QStringLiteral("config_invalid"));
            QCOMPARE(error.details["path"].toString(), QStringLiteral("/actions/record"));
        }
        const auto badKey = withRecord(QJsonObject{{"shortcut", "Ctrl+Shift+Nope"}});
        QCOMPARE(badKey.details["path"].toString(), QStringLiteral("/actions/record/shortcut"));
    }
    // The tray's output submenu and the window's popup read these rows. A timing
    // word goes only on a row it is true for: editing and recording upload or
    // save when you choose, the others right away, and nothing promises a save
    // when there is no output (council round 4).
    void outputRowsSayTimingOnlyWhereItIsTrue() {
        auto document = putgd::Settings::developmentTemplate();
        auto profiles = document["profiles"].toArray(); auto profile = profiles.first().toObject(); profile["id"] = "s3"; profile["label"] = "Archive"; profiles[0] = profile; document["profiles"] = profiles;
        document["captureDefaults"] = QJsonObject{{"destination", "upload"}, {"profileId", "s3"}, {"publicationMode", "default"}};
        auto actions = document["actions"].toObject();
        for (const auto& name : putgd::Settings::actionNames()) { auto action = actions[name].toObject(); action["destination"] = "default"; action.remove("profileId"); action.remove("publicationMode"); actions[name] = action; }
        document["actions"] = actions;
        auto archive = document["archive"].toObject(); archive["keepUploads"] = false; document["archive"] = archive;
        auto summary = putgd::commandtext::outputSummary(document);
        QVERIFY(!summary.mixed); QCOMPARE(summary.tray, QString("Output: Shared link"));
        QCOMPARE(summary.rows, QStringList({"All actions: Shared link · Archive · No local copy", "Capture region & edit · Record screen: Upload when you choose"}));
        // Recording saves locally while editing uploads: separate rows, each true.
        actions["record"] = QJsonObject{{"destination", "local"}, {"profileId", QJsonValue::Null}, {"shortcut", ""}}; actions["window"] = QJsonObject{{"destination", "local"}, {"profileId", QJsonValue::Null}, {"shortcut", ""}};
        archive["keepUploads"] = true; document["archive"] = archive; document["actions"] = actions;
        summary = putgd::commandtext::outputSummary(document);
        QVERIFY(summary.mixed); QCOMPARE(summary.tray, QString("Output: mixed")); QCOMPARE(summary.band, QString("Mixed outputs")); QCOMPARE(summary.exceptions, 2);
        QCOMPARE(summary.rows, QStringList({"Default: Shared link · Archive + local copy", "Capture region & edit: Upload when you choose", "Capture window: Saves locally · Local only", "Record screen: Save when you choose · Local only"}));
        // The rows' pieces, for the window's menu, are built alongside: never split from the rows. A destination name
        // holding the separators stays one segment.
        const auto pieces = [](const putgd::commandtext::OutputSummary& summary) { QStringList out; for (const auto& part : summary.parts) out << part.names + "|" + part.segments.join("|"); return out; };
        QCOMPARE(pieces(summary), QStringList({"Default|Shared link|Archive + local copy", "Capture region & edit|Upload when you choose", "Capture window|Saves locally|Local only", "Record screen|Save when you choose|Local only"}));
        profile["label"] = "Team: A · B"; profiles[0] = profile; document["profiles"] = profiles;
        summary = putgd::commandtext::outputSummary(document);
        QCOMPARE(summary.rows.first(), QString("Default: Shared link · Team: A · B + local copy"));
        QCOMPARE(pieces(summary).first(), QString("Default|Shared link|Team: A · B + local copy"));
        for (int i = 0; i < summary.rows.size(); ++i) QCOMPARE(summary.parts[i].names + ": " + summary.parts[i].segments.join(" · "), summary.rows[i]);
        profile["label"] = "Archive"; profiles[0] = profile; document["profiles"] = profiles;
        // With no output at all nothing is promised.
        document["captureDefaults"] = QJsonObject{{"destination", "local"}, {"profileId", QJsonValue::Null}, {"publicationMode", "default"}};
        archive["keepUploads"] = false; document["archive"] = archive; actions["record"] = QJsonObject{{"shortcut", ""}}; actions["window"] = QJsonObject{{"destination", "default"}, {"shortcut", ""}}; document["actions"] = actions;
        summary = putgd::commandtext::outputSummary(document);
        QCOMPARE(summary.tray, QString("Output: none"));
        QCOMPARE(summary.band, QString("Captures have no output")); QCOMPARE(summary.rows, QStringList({"All actions: Nothing is saved or uploaded"}));
        QCOMPARE(summary.parts.size(), 1); QCOMPARE(summary.parts[0].names, QString("All actions")); QCOMPARE(summary.parts[0].segments, QStringList{"Nothing is saved or uploaded"});
        // Local-only output keeps its concise tray label.
        archive["keepUploads"] = true; document["archive"] = archive;
        summary = putgd::commandtext::outputSummary(document);
        QCOMPARE(summary.tray, QString("Output: Local only"));
        QCOMPARE(summary.band, QString("Captures save locally"));
    }
    void extraHotkeyActionsAndBareKeyRules() {
        QCOMPARE(putgd::Settings::shortcutOrder().size(), 18);
        QCOMPARE(putgd::Settings::hotkeyGroups().size(), 4);
        auto doc = putgd::Settings::defaults();
        for (const auto& extra : putgd::Settings::extraShortcutActionNames()) {
            QVERIFY(!putgd::Settings::actionLabel(extra).isEmpty());
            QVERIFY(doc["actions"].toObject().contains(extra));
            auto copy = doc;
            auto actions = copy["actions"].toObject();
            actions[extra] = QJsonObject{{"shortcut", "Ctrl+Alt+K"}};
            copy["actions"] = actions;
            QVERIFY2(!putgd::Settings::validate(copy), qPrintable(extra));
            const auto parsed = putgd::Settings::fromValidated(copy);
            QCOMPARE(parsed.actions.value(extra).shortcut, QStringLiteral("Ctrl+Alt+K"));
            // Extra fields on shortcut-only entries are rejected.
            actions[extra] = QJsonObject{{"shortcut", ""}, {"destination", "local"}};
            copy["actions"] = actions;
            QCOMPARE(putgd::Settings::validate(copy).details["path"].toString(), QStringLiteral("/actions/") + extra);
        }
        // Bare / Shift-only printable and reserved keys are rejected with shortcut_invalid;
        // F1-F24, Print, Pause, ScrollLock and modified chords are allowed.
        for (const auto& rejected : QStringList{"A", "Shift+A", "Space", "Shift+1", "Tab", "Escape"}) {
            const auto err = putgd::Settings::validateShortcut(rejected);
            QCOMPARE(err.code, QStringLiteral("shortcut_invalid"));
            // A key that can never be a hotkey says so in details.reason, which the Hotkeys recorder reads, not the words.
            QCOMPARE(err.details.value("reason").toString(), rejected == "Tab" || rejected == "Escape" ? QStringLiteral("key_not_allowed") : QString());
            auto copy = doc;
            auto actions = copy["actions"].toObject();
            auto region = actions["region"].toObject();
            region["shortcut"] = rejected;
            actions["region"] = region;
            copy["actions"] = actions;
            QCOMPARE(putgd::Settings::validate(copy).code, QStringLiteral("shortcut_invalid"));
            // Legacy saved configs keep working on load.
            if (rejected != "Tab" && rejected != "Escape")
                QVERIFY2(!putgd::Settings::validate(copy, {}, {}, true), qPrintable(rejected));
        }
        for (const auto& allowed : QStringList{"F12", "Shift+F12", "Print", "Shift+Print", "Pause", "ScrollLock", "Ctrl+Shift+1", "Alt+A", "Meta+F3"}) {
            QVERIFY2(!putgd::Settings::validateShortcut(allowed), qPrintable(allowed));
        }
        QVERIFY(!putgd::Settings::isBareOrShiftAllowedKey(Qt::Key_Dead_Grave));
        QVERIFY(putgd::Settings::isBareOrShiftAllowedKey(Qt::Key_MediaPlay));
    }
    // #2364: textRecognitionEngine is optional, defaults to "paddle" (omitted
    // from defaults), and accepts only "tesseract" or "paddle".
    void textRecognitionEngineDefaultsToPaddleAndValidatesChoices() {
        auto doc = putgd::Settings::developmentTemplate();
        auto validator = [](const QString&, const QJsonObject&) { return putgd::Error{}; };
        QVERIFY(!doc["preferences"].toObject().contains("textRecognitionEngine"));
        QVERIFY(!putgd::Settings::validate(doc, validator));
        const auto implicit = putgd::Settings::fromValidated(doc);
        QCOMPARE(implicit.textRecognitionEngine, QStringLiteral("paddle"));
        QCOMPARE(implicit.recognitionEngine(true), QStringLiteral("paddle"));
        QCOMPARE(implicit.recognitionEngine(false), QStringLiteral("tesseract"));
        auto preferences = doc["preferences"].toObject();
        for (const auto* engine : {"tesseract", "paddle"}) {
            preferences["textRecognitionEngine"] = engine;
            doc["preferences"] = preferences;
            QVERIFY2(!putgd::Settings::validate(doc, validator), engine);
            for (bool ready : {false, true})
                QCOMPARE(putgd::Settings::fromValidated(doc).recognitionEngine(ready), QString::fromLatin1(engine));
        }
        for (const auto& bad : {QJsonValue("Paddle"), QJsonValue("rapidocr"), QJsonValue(""), QJsonValue(1), QJsonValue(true), QJsonValue(QJsonValue::Null)}) {
            preferences["textRecognitionEngine"] = bad;
            doc["preferences"] = preferences;
            const auto err = putgd::Settings::validate(doc, validator);
            QCOMPARE(err.code, QStringLiteral("config_invalid"));
            QCOMPARE(err.details["path"].toString(), QStringLiteral("/preferences/textRecognitionEngine"));
        }
    }
};
QTEST_GUILESS_MAIN(SettingsContract)
#include "test_settings.moc"
