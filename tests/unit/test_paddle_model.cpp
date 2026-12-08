// Pinned PP-OCRv6 Tiny model pack metadata, path safety, integrity
// inspection and removal (#2364).
#include "core/PaddleModel.h"
#include "core/TextJobProtocol.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <sys/stat.h>
#include <unistd.h>

using namespace putgd;

namespace {

paddleModel::Pack syntheticPack() {
 paddleModel::Pack pack;
 pack.id = QStringLiteral("test-pack");
 pack.name = QStringLiteral("Test PP-OCRv5 pack");
 pack.license = QStringLiteral("Apache-2.0");
 pack.languages = {QStringLiteral("eng")};
 const QList<QPair<QString, QByteArray>> items{
  {QStringLiteral("det.onnx"), QByteArray("synthetic-det-payload-0123456789")},
  {QStringLiteral("rec.onnx"), QByteArray("synthetic-rec-payload-abcdefghij")},
  {QStringLiteral("ppocrv5_en_dict.txt"), QByteArray("a\nb\nc\n")},
  {QStringLiteral("LICENSE"), QByteArray("Apache License 2.0\n")},
 };
 for (const auto& [name, bytes] : items) {
  paddleModel::FileSpec spec;
  spec.fileName = name;
  spec.url = QStringLiteral("https://example.test/") + name;
  spec.bytes = bytes.size();
  spec.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
  pack.files.append(spec);
 }
 return pack;
}

void writeSyntheticFiles(const QString& dir) {
 QVERIFY(QDir().mkpath(dir));
 const QList<QPair<QString, QByteArray>> items{
  {QStringLiteral("det.onnx"), QByteArray("synthetic-det-payload-0123456789")},
  {QStringLiteral("rec.onnx"), QByteArray("synthetic-rec-payload-abcdefghij")},
  {QStringLiteral("ppocrv5_en_dict.txt"), QByteArray("a\nb\nc\n")},
  {QStringLiteral("LICENSE"), QByteArray("Apache License 2.0\n")},
 };
 for (const auto& [name, bytes] : items) {
  QFile f(QDir(dir).filePath(name));
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
  QCOMPARE(f.write(bytes), bytes.size());
  f.close();
 }
}

} // namespace

class PaddleModelTest final : public QObject {
 Q_OBJECT
private slots:
 void defaultPackIsCommitPinnedHttpsWithValidDigests() {
  const auto& pack = paddleModel::defaultPack();
  QCOMPARE(pack.id, QStringLiteral("ppocrv6-tiny"));
  QCOMPARE(pack.name, QStringLiteral("PP-OCRv6 Tiny"));
  QCOMPARE(pack.license, QStringLiteral("Apache-2.0"));
  QVERIFY(pack.languages.contains(QStringLiteral("eng")));
  QVERIFY(pack.languages.contains(QStringLiteral("chi_sim")));
  QVERIFY(pack.languages.contains(QStringLiteral("deu")));
  QVERIFY(pack.languages.contains(QStringLiteral("fra")));
  // Uncovered scripts absent from the 6,904-char dict must never be claimed.
  for (const auto& absent : {"rus", "ukr", "ara", "heb", "jpn", "kor", "ell", "hin", "tha", "vie", "chi_tra"}) {
   QVERIFY2(!pack.languages.contains(QLatin1String(absent)), absent);
  }
  QCOMPARE(pack.files.size(), 4);
  QStringList names;
  const QRegularExpression hex64(QStringLiteral("^[0-9a-f]{64}$"));
  qint64 sum = 0;
  for (const auto& f : pack.files) {
   names << f.fileName;
   QVERIFY(!f.fileName.contains('/'));
   QVERIFY(!f.fileName.contains(".."));
   const QUrl url(f.url);
   QVERIFY(url.isValid());
   QCOMPARE(url.scheme(), QStringLiteral("https"));
   // Commit-pinned URLs must carry a full 40-hex commit SHA (never mutable branches like main/master).
   const QRegularExpression commitPinned(QStringLiteral("/(?:resolve|PaddleOCR)/[0-9a-f]{40}/"));
   QVERIFY2(commitPinned.match(f.url).hasMatch(), qPrintable(f.url));
   QVERIFY(f.bytes > 0);
   QVERIFY2(hex64.match(f.sha256).hasMatch(), qPrintable(f.sha256));
   sum += f.bytes;
  }
  QCOMPARE(pack.totalBytes(), sum);
  QVERIFY(names.contains("det.onnx"));
  QVERIFY(names.contains("rec.onnx"));
  QVERIFY(names.contains("ppocrv6_rec.yml"));
  QVERIFY(names.contains("LICENSE"));
 }

 void defaultDirectoryRespectsXdgDataHome() {
  const QByteArray oldXdg = qgetenv("XDG_DATA_HOME");
  const auto restore = qScopeGuard([&] {
   if (oldXdg.isNull()) qunsetenv("XDG_DATA_HOME");
   else qputenv("XDG_DATA_HOME", oldXdg);
  });
  qputenv("XDG_DATA_HOME", "/tmp/putgd-xdg-test");
  QCOMPARE(paddleModel::defaultDirectory(), QStringLiteral("/tmp/putgd-xdg-test/putgd/models/paddleocr"));
  // Relative XDG_DATA_HOME is ignored per XDG Base Directory Specification.
  qputenv("XDG_DATA_HOME", "relative/path");
  QVERIFY(paddleModel::defaultDirectory().endsWith("/.local/share/putgd/models/paddleocr"));
  // Messages name the folder in use, never as a resolved path.
  QCOMPARE(paddleModel::displayDirectory(), QStringLiteral("~/.local/share/putgd/models/paddleocr"));
  qputenv("XDG_DATA_HOME", "/tmp/putgd-xdg-test");
  QCOMPARE(paddleModel::displayDirectory(), QStringLiteral("$XDG_DATA_HOME/putgd/models/paddleocr"));
  QCOMPARE(paddleModel::displayDirectory(QStringLiteral("/tmp/putgd-xdg-test/putgd/models/paddleocr/")), QStringLiteral("$XDG_DATA_HOME/putgd/models/paddleocr"));
  QCOMPARE(paddleModel::displayDirectory(QDir::homePath() + QStringLiteral("/data/paddleocr")), QStringLiteral("the PaddleOCR model folder"));
 }

 void inspectDetectsMissingValidTamperedTruncatedAndSymlinks() {
  QTemporaryDir root;
  const auto pack = syntheticPack();
  const auto dir = root.filePath("models/paddleocr");

  // Missing directory (absent on disk).
  const auto missing = paddleModel::inspect(dir, true, pack);
  QCOMPARE(missing.state, QStringLiteral("missing"));
  QVERIFY(!missing.installed);
  QVERIFY(!missing.directoryExists);
  QCOMPARE(missing.missingFiles.size(), 4);

  // Sol R4 #3: Existing empty directory is distinguished from an absent directory
  // via directoryExists=true so Settings can offer Delete recovery when needed.
  QVERIFY(QDir().mkpath(dir));
  const auto emptyDir = paddleModel::inspect(dir, false, pack);
  QCOMPARE(emptyDir.state, QStringLiteral("missing"));
  QVERIFY(!emptyDir.installed);
  QVERIFY(emptyDir.directoryExists);
  QCOMPARE(emptyDir.missingFiles.size(), 4);

  // Valid installation: both quick (size) and verified (SHA-256) pass.
  writeSyntheticFiles(dir);
  const auto quick = paddleModel::inspect(dir, false, pack);
  QCOMPARE(quick.state, QStringLiteral("installed"));
  QVERIFY(quick.installed);
  QVERIFY(!quick.verified);
  QCOMPARE(quick.bytes, pack.totalBytes());

  const auto verified = paddleModel::inspect(dir, true, pack);
  QCOMPARE(verified.state, QStringLiteral("installed"));
  QVERIFY(verified.installed);
  QVERIFY(verified.verified);
  QCOMPARE(verified.bytes, pack.totalBytes());

  // Same byte size, flipped byte: size check passes, SHA-256 verification catches tampering.
  {
   QFile f(QDir(dir).filePath("det.onnx"));
   QVERIFY(f.open(QIODevice::ReadWrite));
   QByteArray data = f.readAll();
   data[0] = char(data[0] ^ 0x01);
   QVERIFY(f.seek(0));
   QCOMPARE(f.write(data), data.size());
   f.close();
  }
  const auto tampered = paddleModel::inspect(dir, true, pack);
  QCOMPARE(tampered.state, QStringLiteral("corrupt"));
  QVERIFY(!tampered.installed);
  QVERIFY(tampered.invalidFiles.contains("det.onnx"));

  // Truncated file: even size check catches it.
  {
   QFile f(QDir(dir).filePath("rec.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write("short");
   f.close();
  }
  const auto truncated = paddleModel::inspect(dir, false, pack);
  QCOMPARE(truncated.state, QStringLiteral("corrupt"));
  QVERIFY(!truncated.installed);
  QVERIFY(truncated.invalidFiles.contains("rec.onnx"));

  // Symlinked leaf file is refused as corrupt/unsafe.
  writeSyntheticFiles(dir);
  const auto outside = root.filePath("outside.onnx");
  {
   QFile f(outside);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("synthetic-det-payload-0123456789");
   f.close();
  }
  QVERIFY(QFile::remove(QDir(dir).filePath("det.onnx")));
  QCOMPARE(::symlink(QFile::encodeName(outside).constData(), QFile::encodeName(QDir(dir).filePath("det.onnx")).constData()), 0);
  const auto leafLink = paddleModel::inspect(dir, true, pack);
  QCOMPARE(leafLink.state, QStringLiteral("corrupt"));
  QVERIFY(!leafLink.installed);
  QVERIFY(leafLink.invalidFiles.contains("det.onnx"));

  // Symlinked directory is refused as unsafe.
  const auto linkedDir = root.filePath("linked-models");
  QCOMPARE(::symlink(QFile::encodeName(dir).constData(), QFile::encodeName(linkedDir).constData()), 0);
  const auto unsafeDir = paddleModel::inspect(linkedDir, true, pack);
  QCOMPARE(unsafeDir.state, QStringLiteral("unsafe"));
  QVERIFY(!unsafeDir.installed);
 }

 void cleanStaleStagingAndRemoveRespectSymlinks() {
  QTemporaryDir root;
  const auto pack = syntheticPack();
  const auto dir = root.filePath("models/paddleocr");
  writeSyntheticFiles(dir);

  // Sol S4: create properly generated 12-hex staging dirs WITH `.putgd-pack-owner`,
  // plus unmarked, wrong-pack, and wrong-name directories that MUST be preserved.
  const auto writeSentinel = [&](const QString& d, const QByteArray& content) {
   QFile s(QDir(d).filePath(QString::fromLatin1(paddleModel::ownerSentinel)));
   QVERIFY(s.open(QIODevice::WriteOnly));
   s.write(content);
  };
  const auto parentStage = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "paddleocr-0123456789ab");
  QVERIFY(QDir().mkpath(parentStage));
  writeSentinel(parentStage, pack.id.toUtf8() + '\n');
  {
   QFile f(QDir(parentStage).filePath("det.onnx.part"));
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("partial");
  }
  const auto legacyStage = QDir(dir).filePath(QStringLiteral("%1abcdef012345").arg(QString::fromLatin1(paddleModel::stagingPrefix)));
  QVERIFY(QDir().mkpath(legacyStage));
  writeSentinel(legacyStage, pack.id.toUtf8() + '\n');
  {
   QFile f(QDir(legacyStage).filePath("rec.onnx.part"));
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("partial");
  }
  // Unmarked dir matching the 12-hex pattern MUST be preserved (no owner sentinel).
  const auto unmarkedStage = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "paddleocr-fedcba987654");
  QVERIFY(QDir().mkpath(unmarkedStage));
  {
   QFile f(QDir(unmarkedStage).filePath("det.onnx.part"));
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("unmarked");
  }
  // Wrong-pack sentinel MUST be preserved.
  const auto wrongPackStage = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "paddleocr-112233445566");
  QVERIFY(QDir().mkpath(wrongPackStage));
  writeSentinel(wrongPackStage, "other-pack\n");
  // Non-12-hex suffix MUST be preserved even with a matching sentinel.
  const auto wrongNameStage = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "paddleocr-stale123");
  QVERIFY(QDir().mkpath(wrongNameStage));
  writeSentinel(wrongNameStage, pack.id.toUtf8() + '\n');
  // Sol S4: arbitrary user `.part` file must NEVER be deleted by cleanStaleStaging.
  const auto userPart = QDir(dir).filePath("user-notes.part");
  {
   QFile f(userPart);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("keep-this-file");
  }

  paddleModel::cleanStaleStaging(dir, pack);
  QVERIFY(!QFileInfo::exists(parentStage));
  QVERIFY(!QFileInfo::exists(legacyStage));
  QVERIFY(QFileInfo::exists(unmarkedStage));
  QVERIFY(QFileInfo::exists(wrongPackStage));
  QVERIFY(QFileInfo::exists(wrongNameStage));
  QVERIFY(QFileInfo::exists(userPart));
  QVERIFY(QFileInfo::exists(QDir(dir).filePath("det.onnx")));

  // Sol S11: a FIFO planted in place of a model file must never block inspect().
  {
   const auto fifoDir = root.filePath("models/fifo-pack");
   writeSyntheticFiles(fifoDir);
   const auto detPath = QDir(fifoDir).filePath("det.onnx");
   QVERIFY(QFile::remove(detPath));
   QCOMPARE(::mkfifo(QFile::encodeName(detPath).constData(), 0600), 0);
   const auto stFast = paddleModel::inspect(fifoDir, false, pack);
   QCOMPARE(stFast.state, QStringLiteral("corrupt"));
   QVERIFY(stFast.invalidFiles.contains(QStringLiteral("det.onnx")));
   const auto stVerify = paddleModel::inspect(fifoDir, true, pack);
   QCOMPARE(stVerify.state, QStringLiteral("corrupt"));
   QVERIFY(stVerify.invalidFiles.contains(QStringLiteral("det.onnx")));
  }
  // Sol R5 #1: a FIFO planted at the reader lock file must never block inspect().
  {
   const auto fifoLockDir = root.filePath("models/fifo-lock-pack");
   writeSyntheticFiles(fifoLockDir);
   const auto lockPath = root.filePath("models/.putgd-rd-fifo-lock-pack.lock");
   QCOMPARE(::mkfifo(QFile::encodeName(lockPath).constData(), 0600), 0);
   const auto stLock = paddleModel::inspect(fifoLockDir, false, pack);
   QCOMPARE(stLock.state, QStringLiteral("unsafe"));
   QCOMPARE(stLock.error, QStringLiteral("unsafe_reader_lock"));
   QVERIFY(QFile::remove(lockPath));
  }
  // Distinct mutation vs reader lock namespaces: mutating `models/eng.read`
  // must never block reading/inspecting `models/eng`.
  {
   const auto engDir = root.filePath("models/eng");
   const auto engReadDir = root.filePath("models/eng.read");
   writeSyntheticFiles(engDir);
   paddleModel::ModelLock mutLock;
   Error mutErr;
   QVERIFY2(mutLock.acquire(engReadDir, true, mutErr), qPrintable(mutErr.code));
   const auto engSt = paddleModel::inspect(engDir, true, pack);
   QVERIFY(engSt.installed && engSt.verified);
   mutLock.release();
  }

  // Sol S3: world-writable parent directory is rejected consistently by ModelLock,
  // inspect(), cleanStaleStaging(), and remove().
  {
   const auto unsafeParent = root.filePath("unsafe-parent");
   const auto unsafeDir = unsafeParent + "/paddleocr";
   writeSyntheticFiles(unsafeDir);
   QCOMPARE(::chmod(QFile::encodeName(unsafeParent).constData(), 0777), 0);
   const auto restorePerms = qScopeGuard([&] { ::chmod(QFile::encodeName(unsafeParent).constData(), 0700); });
   QCOMPARE(paddleModel::inspect(unsafeDir, false, pack).state, QStringLiteral("unsafe"));
   paddleModel::ModelLock lock;
   Error lockErr;
   QVERIFY(!lock.acquire(unsafeDir, false, lockErr));
   QCOMPARE(lockErr.code, QStringLiteral("ocr_model_unsafe"));
   Error rmErr;
   QVERIFY(!paddleModel::remove(unsafeDir, rmErr, nullptr, pack));
   QCOMPARE(rmErr.code, QStringLiteral("ocr_model_unsafe"));
  }

  // Sol S4: remove() refuses when unexpected user files exist inside the model folder, preserving everything.
  Error err;
  QVERIFY(!paddleModel::remove(dir, err, nullptr, pack));
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  QVERIFY(QFileInfo::exists(userPart));
  QVERIFY(QFileInfo::exists(QDir(dir).filePath("det.onnx")));
  QVERIFY(QFile::remove(userPart));

  // Refuses to remove a symlinked directory, leaving target intact.
  const auto linkedDir = root.filePath("symlink-target");
  QCOMPARE(::symlink(QFile::encodeName(dir).constData(), QFile::encodeName(linkedDir).constData()), 0);
  err = {};
  QVERIFY(!paddleModel::remove(linkedDir, err, nullptr, pack));
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  QVERIFY(QFileInfo::exists(QDir(dir).filePath("det.onnx")));

  // Removes real directory cleanly when it contains only manifest-owned files.
  bool existed = false;
  err = {};
  QVERIFY(paddleModel::remove(dir, err, &existed, pack));
  QVERIFY(!err);
  QVERIFY(existed);
  QVERIFY(!QFileInfo::exists(dir));

  // Removing already-absent directory succeeds with existed == false.
  existed = true;
  QVERIFY(paddleModel::remove(dir, err, &existed, pack));
  QVERIFY(!err);
  QVERIFY(!existed);
 }

 void retiredV5PackUpgradesAndDeletesCleanlyWhileRefusingUserFiles() {
  QTemporaryDir root;
  const auto& v6Pack = paddleModel::defaultPack();
  const auto dir = root.filePath("models/paddleocr");
  QVERIFY(QDir().mkpath(dir));
  const auto writeFile = [&](const QString& path, const QByteArray& bytes) {
   QFile f(path);
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   QCOMPARE(f.write(bytes), bytes.size());
  };
  writeFile(QDir(dir).filePath("det.onnx"), QByteArray("old-v5-det"));
  writeFile(QDir(dir).filePath("rec.onnx"), QByteArray("old-v5-rec"));
  writeFile(QDir(dir).filePath("ppocrv5_en_dict.txt"), QByteArray("a\nb\n"));
  writeFile(QDir(dir).filePath("LICENSE"), QByteArray("Apache-2.0\n"));
  writeFile(QDir(dir).filePath(QString::fromLatin1(paddleModel::ownerSentinel)), QByteArray("ppocrv5-mobile-en\n"));

  // inspect() marks a prior v5 install as corrupt + outdated_pack (never unsafe).
  const auto st = paddleModel::inspect(dir, false, v6Pack);
  QCOMPARE(st.state, QStringLiteral("corrupt"));
  QCOMPARE(st.error, QStringLiteral("outdated_pack"));
  QVERIFY(!st.installed);
  QVERIFY(st.directoryExists);

  // Stale v5 staging directory with v5 owner sentinel is cleaned cleanly.
  const auto staleV5 = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "paddleocr-0123456789ab");
  QVERIFY(QDir().mkpath(staleV5));
  writeFile(QDir(staleV5).filePath(QString::fromLatin1(paddleModel::ownerSentinel)), QByteArray("ppocrv5-mobile-en\n"));
  writeFile(QDir(staleV5).filePath("ppocrv5_en_dict.txt.part"), QByteArray("partial"));
  paddleModel::cleanStaleStaging(dir, v6Pack);
  QVERIFY(!QFileInfo::exists(staleV5));

  // Arbitrary user files inside a v5 directory are STILL strictly refused.
  const auto userNote = QDir(dir).filePath("user-notes.txt");
  writeFile(userNote, QByteArray("keep me"));
  Error err;
  QVERIFY(!paddleModel::remove(dir, err, nullptr, v6Pack));
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  QVERIFY(QFileInfo::exists(userNote));
  QVERIFY(QFile::remove(userNote));

  // Clean v5 directory deletes cleanly without unexpected-file errors.
  bool existed = false;
  err = {};
  QVERIFY2(paddleModel::remove(dir, err, &existed, v6Pack), qPrintable(err.code + ": " + err.message));
  QVERIFY(existed);
  QVERIFY(!QFileInfo::exists(dir));

  // Sol Round 1 #1: Retired filenames (ppocrv5_en_dict.txt) MUST be refused as
  // unexpected whenever the directory does NOT carry a validated retired-pack
  // owner sentinel (missing sentinel, foreign sentinel, or current v6 sentinel).
  for (const auto& [caseName, sentinelBody] : QList<QPair<QString, QByteArray>>{
           {QStringLiteral("missing-sentinel"), QByteArray()},
           {QStringLiteral("foreign-sentinel"), QByteArray("third-party-pack\n")},
           {QStringLiteral("current-v6-sentinel"), QByteArray("ppocrv6-tiny\n")},
       }) {
   const auto badDir = root.filePath(QStringLiteral("neg-") + caseName);
   QVERIFY(QDir().mkpath(badDir));
   const auto retiredFile = QDir(badDir).filePath("ppocrv5_en_dict.txt");
   writeFile(retiredFile, QByteArray("user-owned-file-with-same-name\n"));
   if (!sentinelBody.isEmpty()) {
    writeFile(QDir(badDir).filePath(QString::fromLatin1(paddleModel::ownerSentinel)), sentinelBody);
   }
   const auto badInspect = paddleModel::inspect(badDir, false, v6Pack);
   QVERIFY2(badInspect.error != QStringLiteral("outdated_pack"), qPrintable(caseName));
   Error rmErr;
   QVERIFY2(!paddleModel::remove(badDir, rmErr, nullptr, v6Pack), qPrintable(caseName));
   QCOMPARE(rmErr.code, QStringLiteral("ocr_model_unsafe"));
   QVERIFY2(QFileInfo::exists(retiredFile), qPrintable(caseName));
  }

  // Sol Round 1 #5: Uzbek (missing U+02BB/U+02BC + Cyrillic script) and
  // script-bearing Cyrillic/Traditional-Chinese locales are never classified as covered.
  QVERIFY(!v6Pack.languages.contains(QStringLiteral("uzb")));
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("uz_UZ")).uncoveredLocale);
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("uz_UZ@cyrillic")).uncoveredLocale);
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("uz_Cyrl_UZ")).uncoveredLocale);
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("de_DE@cyrillic")).uncoveredLocale);
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("zh_Hant_TW")).uncoveredLocale);
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("zh-Hant-CN")).uncoveredLocale);
  QCOMPARE(textjob::paddleAutomaticLanguages(QStringLiteral("zh-Hant-CN")).uncoveredId, QStringLiteral("chi_tra"));
  QVERIFY(textjob::paddleAutomaticLanguages(QStringLiteral("zh_HK")).uncoveredLocale);
  // systemLocaleName() selects one effective POSIX locale (LC_ALL > LC_CTYPE >
  // LC_MESSAGES > LANG) preserving base language, script, and @modifier together
  // (Sol Round 2 #2, Round 3 #1).
  {
   const QByteArray prevLcAll = qgetenv("LC_ALL");
   const QByteArray prevLcCtype = qgetenv("LC_CTYPE");
   const QByteArray prevLcMessages = qgetenv("LC_MESSAGES");
   const QByteArray prevLang = qgetenv("LANG");
   const auto restore = qScopeGuard([&] {
    auto putOrUnset = [](const char* key, const QByteArray& val) {
     if (val.isNull()) qunsetenv(key);
     else qputenv(key, val);
    };
    putOrUnset("LC_ALL", prevLcAll);
    putOrUnset("LC_CTYPE", prevLcCtype);
    putOrUnset("LC_MESSAGES", prevLcMessages);
    putOrUnset("LANG", prevLang);
   });
   auto clearAll = [] {
    qunsetenv("LC_ALL");
    qunsetenv("LC_CTYPE");
    qunsetenv("LC_MESSAGES");
    qunsetenv("LANG");
   };

   // 1. LC_ALL overrides all other categories and preserves @modifier.
   clearAll();
   qputenv("LC_ALL", "uz_UZ.UTF-8@cyrillic");
   qputenv("LC_CTYPE", "de_DE.UTF-8");
   qputenv("LC_MESSAGES", "en_US.UTF-8");
   qputenv("LANG", "en_US.UTF-8");
   QCOMPARE(textjob::systemLocaleName(), QStringLiteral("uz_UZ.UTF-8@cyrillic"));
   QVERIFY(textjob::paddleAutomaticLanguages(textjob::systemLocaleName()).uncoveredLocale);

   // 2. Mixed categories: LC_CTYPE=ms_Arab_MY.UTF-8 + LC_MESSAGES=ms_MY.UTF-8
   //    must preserve the Arab script instead of collapsing to Latin `ms`.
   clearAll();
   qputenv("LC_CTYPE", "ms_Arab_MY.UTF-8");
   qputenv("LC_MESSAGES", "ms_MY.UTF-8");
   qputenv("LANG", "en_US.UTF-8");
   const QString mixedArab = textjob::systemLocaleName();
   QCOMPARE(mixedArab, QStringLiteral("ms_Arab_MY.UTF-8"));
   QVERIFY(textjob::paddleAutomaticLanguages(mixedArab).uncoveredLocale);

   // 3. LC_MESSAGES wins over LANG when LC_ALL/LC_CTYPE are unset and preserves script.
   clearAll();
   qputenv("LC_MESSAGES", "zh_Hant_CN.UTF-8");
   qputenv("LANG", "zh_CN.UTF-8");
   const QString mixedHant = textjob::systemLocaleName();
   QCOMPARE(mixedHant, QStringLiteral("zh_Hant_CN.UTF-8"));
   const auto hantAuto = textjob::paddleAutomaticLanguages(mixedHant);
   QVERIFY(hantAuto.uncoveredLocale);
   QCOMPARE(hantAuto.uncoveredId, QStringLiteral("chi_tra"));

   // 4. LANG applies when higher categories are unset.
   clearAll();
   qputenv("LANG", "de_DE.UTF-8");
   QCOMPARE(textjob::systemLocaleName(), QStringLiteral("de_DE.UTF-8"));
   const auto deuAuto = textjob::paddleAutomaticLanguages(textjob::systemLocaleName());
   QVERIFY(!deuAuto.uncoveredLocale);
   QCOMPARE(deuAuto.languages, QStringList({QStringLiteral("deu"), QStringLiteral("eng")}));
  }
  // Covered locales with neutral modifiers or Simplified Chinese script stay covered.
  QVERIFY(!textjob::paddleAutomaticLanguages(QStringLiteral("de_DE@euro")).uncoveredLocale);
  QCOMPARE(textjob::paddleAutomaticLanguages(QStringLiteral("de_DE@euro")).languages,
           QStringList({QStringLiteral("deu"), QStringLiteral("eng")}));
  QVERIFY(!textjob::paddleAutomaticLanguages(QStringLiteral("zh_CN")).uncoveredLocale);
  QVERIFY(!textjob::paddleAutomaticLanguages(QStringLiteral("zh_SG")).uncoveredLocale);
  QVERIFY(!textjob::paddleAutomaticLanguages(QStringLiteral("zh_Hans_HK")).uncoveredLocale);
 }
};

QTEST_GUILESS_MAIN(PaddleModelTest)
#include "test_paddle_model.moc"
