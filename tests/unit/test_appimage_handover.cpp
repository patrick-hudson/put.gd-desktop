#include "app/AppImageHandover.h"
#include "app/DiagnosticsBundle.h"
#include "app/HistoryService.h"
#include "app/LocalServer.h"
#include "app/LoginStartup.h"
#include "app/OcrModelService.h"
#include "app/OperationService.h"
#include "app/PageService.h"
#include "app/SetupService.h"
#include "app/UiProcessController.h"
#include "app/UpdateService.h"
#include "core/SettingsService.h"
#include "fixtures/ElfImage.h"
#include "fixtures/Waits.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <memory>

using namespace putgd;
using namespace putgd::handover;

namespace {
const QString kStableInfo = QStringLiteral("zsync|https://app.put.gd/dl/stable/appimage.zsync");
const QString kNightlyInfo = QStringLiteral("zsync|https://app.put.gd/dl/nightly/appimage.zsync");

BusyProbes allIdleProbes() {
 auto idle = [] { return false; };
 return BusyProbes{idle, idle, idle, idle, idle, idle, idle, idle, idle,
                   idle, idle, idle, idle, idle, idle, idle, idle, idle};
}

void writeExecutable(const QString& path, const QByteArray& bytes) {
 QFile file(path);
 QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
 QCOMPARE(file.write(bytes), bytes.size());
 file.close();
 QVERIFY(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

QJsonObject callDispatch(LocalServer& server, const QString& method, const QJsonObject& params) {
 QJsonObject reply;
 bool done = false;
 server.dispatch(
     {{"schemaVersion", 1},
      {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
      {"session", server.socketPath()},
      {"method", method},
      {"params", params}},
     [&](Error error, QJsonObject result) {
      done = true;
      reply = {{"ok", !error}, {"error", error.toJson()}, {"result", result}};
     });
 QTEST_ASSERT(done);
 return reply;
}
} // namespace

class AppImageHandoverContract : public QObject {
 Q_OBJECT
private slots:
 void eligibilityRules_data() {
  QTest::addColumn<bool>("runningIsAppImage");
  QTest::addColumn<QString>("runningPath");
  QTest::addColumn<QString>("runningVersion");
  QTest::addColumn<QString>("runningChannel");
  QTest::addColumn<QString>("runningInfo");
  QTest::addColumn<bool>("runningFileExists");
  QTest::addColumn<bool>("runningFileChanged");
  QTest::addColumn<QString>("candidatePath");
  QTest::addColumn<QString>("candidateVersion");
  QTest::addColumn<QString>("candidateChannel");
  QTest::addColumn<QString>("candidateInfo");
  QTest::addColumn<bool>("candidateOwned");
  QTest::addColumn<bool>("candidateExec");
  QTest::addColumn<bool>("candidateMagic");
  QTest::addColumn<bool>("expectedEligible");
  QTest::addColumn<QString>("expectedReason");

  QTest::newRow("system-resident-refused")
      << false << "/usr/bin/putgd" << "26.1221.9027" << "stable" << "" << true << false
      << "/home/u/putgd-26.1223.10954.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << true << false << "not_appimage";

  QTest::newRow("same-unchanged-image-refused")
      << true << "/home/u/putgd.AppImage" << "26.1223.10000" << "stable" << kStableInfo << true << false
      << "/home/u/putgd.AppImage" << "26.1223.10000" << "stable" << kStableInfo
      << true << true << true << false << "same_image";

  QTest::newRow("file-deleted-same-version-replaced-at-same-path-allowed")
      << true << "/home/u/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "/home/u/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo
      << true << true << true << true << "file_replaced";

  QTest::newRow("file-deleted-newer-name-allowed")
      << true << "/home/u/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "/home/u/putgd-26.1223.10954.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << true << true << "file_gone";

  QTest::newRow("file-replaced-in-place-allowed")
      << true << "/home/u/putgd.AppImage" << "26.1223.10000" << "stable" << kStableInfo << true << true
      << "/home/u/putgd.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << true << true << "file_replaced";

  QTest::newRow("newer-beside-existing-old-allowed")
      << true << "/home/u/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo << true << false
      << "/home/u/Downloads/putgd-26.1223.10954.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << true << true << "newer_version";

  QTest::newRow("newer-nightly-beside-existing-old-allowed")
      << true << "/home/u/putgd-26.1222.9000-nightly.AppImage" << "26.1222.9000-nightly" << "nightly" << kNightlyInfo << true << false
      << "/home/u/putgd-26.1223.10954-nightly.AppImage" << "26.1223.10954-nightly" << "nightly" << kNightlyInfo
      << true << true << true << true << "newer_version";

  QTest::newRow("older-beside-existing-newer-refused")
      << true << "/home/u/putgd-26.1223.10954.AppImage" << "26.1223.10954" << "stable" << kStableInfo << true << false
      << "/home/u/putgd-26.1221.9027.AppImage" << "26.1221.9027" << "stable" << kStableInfo
      << true << true << true << false << "not_newer";

  QTest::newRow("same-version-other-path-while-old-present-refused")
      << true << "/home/u/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo << true << false
      << "/home/u/Downloads/putgd-26.1223.10000.AppImage" << "26.1223.10000" << "stable" << kStableInfo
      << true << true << true << false << "not_newer";

  QTest::newRow("cross-channel-stable-to-nightly-refused")
      << true << "/home/u/putgd-26.1221.9027.AppImage" << "26.1221.9027" << "stable" << kStableInfo << false << false
      << "/home/u/putgd-26.1223.10954-nightly.AppImage" << "26.1223.10954-nightly" << "nightly" << kNightlyInfo
      << true << true << true << false << "channel_mismatch";

  QTest::newRow("tagged-to-untagged-dev-refused")
      << true << "/home/u/putgd-26.1221.9027.AppImage" << "26.1221.9027" << "stable" << kStableInfo << false << false
      << "/home/u/putgd-dev.AppImage" << "26.1223.10954-dev+g1234" << "" << ""
      << true << true << true << false << "channel_mismatch";

  QTest::newRow("untagged-dev-replaced-after-delete-allowed")
      << true << "/home/u/putgd-dev-old.AppImage" << "26.1223.10000-dev+gaaaa" << "" << "" << false << false
      << "/home/u/putgd-dev-new.AppImage" << "26.1223.10954-dev+gbbbb" << "" << ""
      << true << true << true << true << "file_gone";

  QTest::newRow("candidate-not-owned-refused")
      << true << "/home/u/old.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "/tmp/foreign.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << false << true << true << false << "not_owned";

  QTest::newRow("candidate-not-executable-refused")
      << true << "/home/u/old.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "/home/u/new.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << false << true << false << "not_executable";

  QTest::newRow("candidate-not-appimage-magic-refused")
      << true << "/home/u/old.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "/home/u/script.sh" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << false << false << "not_appimage_file";

  QTest::newRow("relative-candidate-refused")
      << true << "/home/u/old.AppImage" << "26.1223.10000" << "stable" << kStableInfo << false << false
      << "putgd-new.AppImage" << "26.1223.10954" << "stable" << kStableInfo
      << true << true << true << false << "invalid_candidate";
 }

 void eligibilityRules() {
  QFETCH(bool, runningIsAppImage);
  QFETCH(QString, runningPath);
  QFETCH(QString, runningVersion);
  QFETCH(QString, runningChannel);
  QFETCH(QString, runningInfo);
  QFETCH(bool, runningFileExists);
  QFETCH(bool, runningFileChanged);
  QFETCH(QString, candidatePath);
  QFETCH(QString, candidateVersion);
  QFETCH(QString, candidateChannel);
  QFETCH(QString, candidateInfo);
  QFETCH(bool, candidateOwned);
  QFETCH(bool, candidateExec);
  QFETCH(bool, candidateMagic);
  QFETCH(bool, expectedEligible);
  QFETCH(QString, expectedReason);

  const FileIdentity startupId{true, 1, 100, 50000, 1700000000, 0};
  const FileIdentity changedId{true, 1, 200, 51000, 1700000005, 0};
  const FileIdentity otherId{true, 1, 300, 52000, 1700000010, 0};

  RunningAppImage running;
  running.isAppImage = runningIsAppImage;
  running.imagePath = runningPath;
  running.startupIdentity = startupId;
  running.updateInfo = runningInfo;
  running.version = runningVersion;
  running.channel = runningChannel;

  CandidateAppImage candidate{candidatePath, candidateVersion, candidateChannel, QStringLiteral("settings"), false};

  CandidateInspector inspector;
  inspector.canonicalPath = [](const QString& p) { return p; };
  inspector.identity = [&](const QString& p) -> FileIdentity {
   if (p == runningPath) {
    if (!runningFileExists) return p == candidatePath ? otherId : FileIdentity{};
    return runningFileChanged ? changedId : startupId;
   }
   if (p == candidatePath) return otherId;
   return {};
  };
  inspector.ownedByUser = [&](const QString&) { return candidateOwned; };
  inspector.executable = [&](const QString&) { return candidateExec; };
  inspector.isAppImage = [&](const QString&) { return candidateMagic; };
  inspector.updateInformation = [&](const QString&) { return candidateInfo; };

  const auto result = evaluateEligibility(running, candidate, inspector);
  QCOMPARE(result.eligible, expectedEligible);
  QCOMPARE(result.reason, expectedReason);
 }

 void eligibilityOnRealFilesystem() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const auto oldPath = dir.filePath("putgd-26.1221.9027-x86_64.AppImage");
  const auto newPath = dir.filePath("putgd-26.1223.10954-x86_64.AppImage");
  writeExecutable(oldPath, test::elfImage(kStableInfo.toUtf8()));
  writeExecutable(newPath, test::elfImage(kStableInfo.toUtf8()));

  RunningAppImage running;
  running.isAppImage = true;
  running.imagePath = QFileInfo(oldPath).canonicalFilePath();
  running.startupIdentity = fileIdentity(running.imagePath);
  running.updateInfo = LoginStartup::appImageUpdateInformation(running.imagePath);
  running.version = QStringLiteral("26.1221.9027");
  running.channel = QStringLiteral("stable");
  QVERIFY(running.startupIdentity.valid);
  QCOMPARE(running.updateInfo, kStableInfo);

  // Clicking the exact same unchanged AppImage does not trigger handover.
  auto res = evaluateEligibility(running, {oldPath, "26.1221.9027", "stable", "settings", false});
  QVERIFY(!res.eligible);
  QCOMPARE(res.reason, QStringLiteral("same_image"));

  // Opening a strictly newer AppImage beside the intact old one triggers handover.
  res = evaluateEligibility(running, {newPath, "26.1223.10954", "stable", "settings", false});
  QVERIFY(res.eligible);
  QCOMPARE(res.reason, QStringLiteral("newer_version"));

  // Replacing the running AppImage in place triggers handover even with same path.
  QVERIFY(QFile::remove(oldPath));
  QVERIFY(QFile::rename(newPath, oldPath));
  res = evaluateEligibility(running, {oldPath, "26.1223.10954", "stable", "settings", false});
  QVERIFY(res.eligible);
  QCOMPARE(res.reason, QStringLiteral("file_replaced"));

  // Deleting the running AppImage and putting a file at a different path triggers file_gone.
  QVERIFY(QFile::remove(oldPath));
  const auto thirdPath = dir.filePath("putgd-26.1221.9027-copy.AppImage");
  writeExecutable(thirdPath, test::elfImage(kStableInfo.toUtf8()));
  res = evaluateEligibility(running, {thirdPath, "26.1221.9027", "stable", "settings", false});
  QVERIFY(res.eligible);
  QCOMPARE(res.reason, QStringLiteral("file_gone"));
 }

 // Test per part: every single subsystem in BusyProbes blocks handover individually
 // when busy, and fails closed if left unwired (null).
 void busyCheckCoversEveryPart_data() {
  QTest::addColumn<int>("index");
  QTest::addColumn<QString>("part");
  const QList<QPair<int, QString>> parts{
      {0, "recording"},
      {1, "scroll_capture"},
      {2, "image_editor"},
      {3, "capture"},
      {4, "sensitive_check"},
      {5, "upload"},
      {6, "text_recognition"},
      {7, "history"},
      {8, "album"},
      {9, "setup"},
      {10, "update_install"},
      {11, "ocr_download"},
      {12, "diagnostics"},
      {13, "clipboard"},
      {14, "cleanup"},
      {15, "shortcut_recording"},
      {16, "ui_busy"},
      {17, "unsaved_settings"},
  };
  for (const auto& [idx, name] : parts)
   QTest::newRow(qPrintable(name)) << idx << name;
 }

 void busyCheckCoversEveryPart() {
  QFETCH(int, index);
  QFETCH(QString, part);

  const auto selectField = [](BusyProbes& p, int i) -> std::function<bool()>* {
   std::function<bool()>* fields[] = {
       &p.recording, &p.scrollCapture, &p.imageEditor, &p.captureOrSelection,
       &p.sensitiveCheck, &p.uploads, &p.textRecognition, &p.historyWork,
       &p.albumWork, &p.setupWork, &p.updateInstall, &p.ocrModelDownload,
       &p.diagnosticsBundle, &p.clipboardWork, &p.manualCleanup,
       &p.shortcutRecording, &p.uiCommandOrTransition, &p.unsavedSettingsCheckpoint,
   };
   return fields[i];
  };

  // All idle => not busy.
  const auto clean = checkBusy(allIdleProbes());
  QVERIFY(!clean.busy);
  QVERIFY(clean.part.isEmpty());
  QVERIFY(clean.reason.isEmpty());

  // Setting only this one part to true blocks handover with its exact part and reason.
  auto busyProbes = allIdleProbes();
  *selectField(busyProbes, index) = [] { return true; };
  const auto busy = checkBusy(busyProbes);
  QVERIFY(busy.busy);
  QCOMPARE(busy.part, part);
  QVERIFY(!busy.reason.isEmpty());

  // Leaving only this one part unwired (null) fails closed as busy.
  auto missingProbes = allIdleProbes();
  *selectField(missingProbes, index) = {};
  const auto missing = checkBusy(missingProbes);
  QVERIFY(missing.busy);
  QCOMPARE(missing.part, QStringLiteral("unconfigured_") + part);
  QVERIFY(!missing.reason.isEmpty());
 }

 void uiBusyReasonsAndCheckpointState() {
  for (const auto& part : {"unsaved_settings", "unsaved_album", "open_dialog", "shortcut_recording", "ui_busy", "unknown"})
   QVERIFY(!busyReasonForUiPart(QString::fromLatin1(part)).isEmpty());

  QVERIFY(!hasUnsavedSettingsState({}));
  QVERIFY(!hasUnsavedSettingsState({{"dirty", false}, {"conflict", false}, {"autosaveBlocked", false},
                                    {"provisionalProfile", QJsonObject{}},
                                    {"profileEditors", QJsonArray{QJsonObject{{"providers", QJsonObject{{"s3", QJsonObject{}}}}}}}}));
  QVERIFY(hasUnsavedSettingsState({{"dirty", true}}));
  QVERIFY(hasUnsavedSettingsState({{"conflict", true}}));
  QVERIFY(hasUnsavedSettingsState({{"autosaveBlocked", true}}));
  QVERIFY(hasUnsavedSettingsState({{"provisionalProfile", QJsonObject{{"id", "p1"}}}}));
  QVERIFY(hasUnsavedSettingsState({{"profileEditors", QJsonArray{QJsonObject{{"providers", QJsonObject{{"s3", QJsonObject{}}, {"b2", QJsonObject{}}}}}}}}));
 }

 void legacy9027DetectionAndWarning() {
  const QJsonObject stable9027Status{
      {"build", QJsonObject{{"version", "26.1221.9027"}, {"kind", "stable"}, {"channel", "stable"}, {"packageTarget", "appimage"}}},
      {"install", QJsonObject{{"image", "/home/u/Applications/putgd-26.1221.9027-x86_64.AppImage"}}},
  };
  const auto legacy = parseLegacyUpdateStatus(stable9027Status);
  QVERIFY(legacy.isAppImage);
  QCOMPARE(legacy.version, QStringLiteral("26.1221.9027"));
  QCOMPARE(legacy.imagePath, QStringLiteral("/home/u/Applications/putgd-26.1221.9027-x86_64.AppImage"));

  // File deleted: warn.
  QVERIFY(shouldWarnLegacyResident(legacy, "/home/u/Applications/putgd-26.1221.9027-x86_64.AppImage", "26.1221.9027",
                                   [](const QString&) { return false; }));
  // Newer version downloaded beside old one: warn.
  QVERIFY(shouldWarnLegacyResident(legacy, "/home/u/Downloads/putgd-26.1223.10954-x86_64.AppImage", "26.1223.10954",
                                   [](const QString&) { return true; }));
  // Replaced in place at same path with newer version: warn.
  QVERIFY(shouldWarnLegacyResident(legacy, "/home/u/Applications/putgd-26.1221.9027-x86_64.AppImage", "26.1223.10954",
                                   [](const QString&) { return true; }));
  // Exact same unchanged file and version: do not warn.
  QVERIFY(!shouldWarnLegacyResident(legacy, "/home/u/Applications/putgd-26.1221.9027-x86_64.AppImage", "26.1221.9027",
                                    [](const QString&) { return true; }));

  // Non-AppImage (DEB) resident: do not warn as replaced AppImage.
  const QJsonObject debStatus{
      {"build", QJsonObject{{"version", "26.1221.9027"}, {"kind", "stable"}, {"channel", "stable"}, {"packageTarget", "debian13"}}},
      {"install", QJsonObject{{"image", QJsonValue::Null}}},
  };
  const auto deb = parseLegacyUpdateStatus(debStatus);
  QVERIFY(!deb.isAppImage);
  QVERIFY(!shouldWarnLegacyResident(deb, "/home/u/putgd-26.1223.10954.AppImage", "26.1223.10954",
                                    [](const QString&) { return false; }));
 }

 void waitForProcessExitWaitsAndNeverKills() {
  // Fast exiting process returns true.
  QProcess fast;
  fast.start("/bin/sh", {"-c", "sleep 0.1"});
  QVERIFY(fast.waitForStarted(3000));
  const qint64 fastPid = fast.processId();
  const quint64 fastStart = processStartTime(fastPid);
  QVERIFY(fastStart > 0);
  QVERIFY(waitForProcessExit(fastPid, fastStart, 5000));
  QVERIFY(fast.waitForFinished(3000));

  // Long running process times out cleanly without sending any signal.
  QProcess slow;
  slow.start("/bin/sh", {"-c", "sleep 30"});
  QVERIFY(slow.waitForStarted(3000));
  const qint64 slowPid = slow.processId();
  const quint64 slowStart = processStartTime(slowPid);
  QVERIFY(slowStart > 0);
  QVERIFY(!waitForProcessExit(slowPid, slowStart, 200));
  QCOMPARE(slow.state(), QProcess::Running);
  slow.kill();
  slow.waitForFinished(3000);
 }

 void localServerHandoverValidationAndStoppingGate() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  SettingsService settings(dir.filePath("config.json"));
  ProviderRegistry providers;
  UnavailableSource source;
  OperationService operations(dir.filePath("data"), settings, providers, source);
  HistoryService history(operations);
  LocalServer server(settings, operations, history);
  QVERIFY(server.listen(dir.filePath("rt")));

  // Without a handler, returns handover_unavailable.
  auto res = callDispatch(server, "app.handover",
                          {{"image", "/tmp/a.AppImage"}, {"version", "26.1223.1"}, {"channel", "stable"},
                           {"view", "settings"}, {"background", false}});
  QVERIFY(!res["ok"].toBool());
  QCOMPARE(res["error"].toObject()["code"].toString(), QStringLiteral("handover_unavailable"));

  // Relative path or bad channel or bad view is rejected as invalid_request.
  bool called = false;
  server.setHandoverHandler([&](const QJsonObject&, JsonReply reply) {
   called = true;
   reply({}, {{"handedOver", false}, {"eligible", false}});
  });
  for (const auto& bad : QList<QJsonObject>{
           {{"image", "relative.AppImage"}, {"version", "1"}, {"channel", "stable"}, {"view", "settings"}, {"background", false}},
           {{"image", "/tmp/a.AppImage"}, {"version", "1"}, {"channel", "beta"}, {"view", "settings"}, {"background", false}},
           {{"image", "/tmp/a.AppImage"}, {"version", "1"}, {"channel", "stable"}, {"view", "about"}, {"background", false}},
           {{"image", "/tmp/a.AppImage"}, {"version", "1"}, {"channel", "stable"}, {"view", "settings"}},
       }) {
   res = callDispatch(server, "app.handover", bad);
   QVERIFY(!res["ok"].toBool());
   QCOMPARE(res["error"].toObject()["code"].toString(), QStringLiteral("invalid_request"));
   QVERIFY(!called);
  }

  // Valid params reach handler.
  res = callDispatch(server, "app.handover",
                     {{"image", "/tmp/a.AppImage"}, {"version", "26.1223.1"}, {"channel", "stable"},
                      {"view", "settings"}, {"background", false}});
  QVERIFY(res["ok"].toBool());
  QVERIFY(called);

  // Once stopping is armed, every new request (including ui.show and app.handover) fails with ui_stopping.
  server.setStopping(true);
  called = false;
  for (const auto& method : {"app.handover", "ui.show", "diagnostics"}) {
   const QJsonObject params = QString::fromLatin1(method) == "app.handover"
                                  ? QJsonObject{{"image", "/tmp/a.AppImage"}, {"version", "1"}, {"channel", ""}, {"view", "settings"}, {"background", false}}
                                  : QString::fromLatin1(method) == "ui.show"
                                        ? QJsonObject{{"view", "settings"}}
                                        : QJsonObject{};
   res = callDispatch(server, QString::fromLatin1(method), params);
   QVERIFY(!res["ok"].toBool());
   QCOMPARE(res["error"].toObject()["code"].toString(), QStringLiteral("ui_stopping"));
  }
  QVERIFY(!called);
 }

 void realSubsystemIdleProbesReportFalseAtRest() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  SettingsService settings(dir.filePath("config.json"));
  CredentialStore credentials;
  ProviderRegistry providers;
  UnavailableSource source;
  OperationService operations(dir.filePath("data"), settings, providers, source);
  HistoryService history(operations);
  PageService pages(operations);
  SetupService setup(settings, credentials, [](const QString&, const QJsonObject&, std::function<void(Error)> done) { done({}); });
  UpdateService updates(settings, dir.filePath("state"), QStringLiteral("/bin/false"));
  OcrModelService ocrModels(settings, QStringLiteral("/bin/false"), {}, dir.filePath("ocr"));
  DiagnosticsBundles bundles(operations, dir.filePath("state"));
  UiProcessController ui(dir.filePath("s.sock"), QStringLiteral("epoch"), QStringLiteral("/bin/false"), [](const QJsonObject&) { return Error{}; });

  const BusyProbes probes{
      [&] { return operations.recording().active(); },
      [&] { return operations.scroll().active(); },
      [&] { return operations.hasActiveEditor(); },
      [&] { return operations.hasActiveCaptureOrSelection(); },
      [&] { return operations.hasActiveSensitiveCheck(); },
      [&] { return operations.hasActiveUploads(); },
      [&] { return operations.text().active(); },
      [&] { return history.active(); },
      [&] { return pages.busy(); },
      [&] { return setup.busy(); },
      [&] { return updates.installing(); },
      [&] { return ocrModels.downloading(); },
      [&] { return bundles.busy(); },
      [&] { return operations.hasActiveClipboardWork(); },
      [&] { return operations.manualCleanupRunning(); },
      [&] { return ui.shortcutRecording(); },
      [&] { return ui.busyTransitionOrCommand(); },
      [&] { return !ui.helperReady() && ui.hasUnsavedCheckpoint(); },
  };
  const auto state = checkBusy(probes);
  QVERIFY2(!state.busy, qPrintable(state.part + ": " + state.reason));
 }
};

QTEST_GUILESS_MAIN(AppImageHandoverContract)
#include "test_appimage_handover.moc"
