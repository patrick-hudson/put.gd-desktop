#include "fixtures/U2Fixtures.h"
#include "app/LocalServer.h"
#include "client/SessionClient.h"
#include <QLocalSocket>
#include <QLocalServer>
#include <QProcess>
#include <QImage>
#include <QScopeGuard>
#include <QElapsedTimer>
#include <QProcessEnvironment>
#include <QDir>
#include <QFileInfo>
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;
class CliContract:public QObject {
 Q_OBJECT
 static QJsonObject raw(const QString& path,const QByteArray& bytes) {QLocalSocket socket;socket.connectToServer(path);if(!socket.waitForConnected(1000))return {};socket.write(bytes);QElapsedTimer timer;timer.start();QByteArray response;while(timer.elapsed()<putgd::test::scaled(5000)&&!response.contains('\n')) {QCoreApplication::processEvents();response+=socket.readAll();putgd::test::settle(1);}return QJsonDocument::fromJson(response).object();}
private slots:
 void stdinParametersStayOutOfProcessArguments(){
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;
  OperationService ops(d.filePath("data"),settings,registry,source);HistoryService history(ops);LocalServer server(settings,ops,history);QVERIFY(server.listen(d.filePath("runtime")));PUTGD_TRY_VERIFY(ops.ready());
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"--params-stdin","settings.patch"});QVERIFY(client.waitForStarted());
  client.write(QJsonDocument(QJsonObject{{"expectedRevision",settings.revision()},{"patch",QJsonObject{{"preferences",QJsonObject{{"notifications",false}}}}}}).toJson(QJsonDocument::Compact));client.closeWriteChannel();
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),0);QVERIFY(!settings.snapshot().notifications);QVERIFY(QJsonDocument::fromJson(client.readAllStandardOutput()).object()["ok"].toBool());
  client.start(PUTGD_CLI_PATH,{"--params-stdin","capabilities","{}"});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),1);
  client.start(PUTGD_CLI_PATH,{"--params-stdin","capabilities"});QVERIFY(client.waitForStarted());client.write(QByteArray(1024*1024+1,'x'));client.closeWriteChannel();PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(QJsonDocument::fromJson(client.readAllStandardOutput()).object()["error"].toObject()["code"].toString(),QString("request_too_large"));
 }

 // #2803: a CLI patch over a file the resident can't load keeps that file and says where.
 void patchKeepsAnUnreadableFile(){
  QTemporaryDir d;const auto path=d.filePath("config.json");const QByteArray old("{\"profiles\": [\"synthetic\"");
  {QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write(old),old.size());}
  ProviderRegistry registry;SettingsService settings(path);QVERIFY(settings.revision().isEmpty());Source source;
  OperationService ops(d.filePath("data"),settings,registry,source);HistoryService history(ops);LocalServer server(settings,ops,history);QVERIFY(server.listen(d.filePath("runtime")));PUTGD_TRY_VERIFY(ops.ready());
  const auto params=QJsonDocument(QJsonObject{{"expectedRevision",settings.metadata()["observedRevision"]},{"patch",QJsonObject{{"preferences",QJsonObject{{"notifications",false}}}}}}).toJson(QJsonDocument::Compact);
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"settings.patch",QString::fromUtf8(params)});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);
  const auto response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QVERIFY(response["ok"].toBool());QVERIFY(!settings.snapshot().notifications);
  const auto copies=QDir(d.path()).entryInfoList({"config.unreadable-*.json"},QDir::Files);QCOMPARE(copies.size(),1);
  QFile copy(copies.first().filePath());QVERIFY(copy.open(QIODevice::ReadOnly));QCOMPARE(copy.readAll(),old);
  QCOMPARE(response["result"].toObject()["unreadableCopy"].toString(),copies.first().filePath());
 }
 // #190: history.preview takes exactly one history ID and waits for the
 // decode: the CLI and History give it longer than other history methods.
 void credentialEntryIsRejectedBeforeConnecting() {
  QTemporaryDir d;QLocalServer server;server.setSocketOptions(QLocalServer::UserAccessOption);QVERIFY(server.listen(d.filePath("session.sock")));int connections=0;
  connect(&server,&QLocalServer::newConnection,this,[&]{++connections;auto* socket=server.nextPendingConnection();socket->setParent(&server);socket->disconnectFromServer();});
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"setup.storeCredentials","{\"accessKey\":\"synthetic-access\",\"secretKey\":\"synthetic-secret\"}"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),1);const auto output=client.readAllStandardOutput();const auto response=QJsonDocument::fromJson(output).object();
  QCOMPARE(response["error"].toObject()["code"].toString(),QString("credentials_require_settings"));QCOMPARE(connections,0);QVERIFY(!server.hasPendingConnections());QVERIFY(!output.contains("synthetic-access"));QVERIFY(!output.contains("synthetic-secret"));QVERIFY(client.readAllStandardError().isEmpty());
 }
 void credentialRevealIsRejectedBeforeConnecting() {
  QTemporaryDir dir;QLocalServer server;server.setSocketOptions(QLocalServer::UserAccessOption);QVERIFY(server.listen(dir.filePath("session.sock")));
  int connections=0;connect(&server,&QLocalServer::newConnection,this,[&]{++connections;});
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"setup.revealCredentialSecret"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),1);
  const auto response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();
  QCOMPARE(response["error"].toObject()["code"].toString(),QString("credentials_require_settings"));
  QCOMPARE(connections,0);QVERIFY(!server.hasPendingConnections());
  QVERIFY(client.readAllStandardError().isEmpty());
 }
 // #3769: setup.testDestination rejects inline credentials in argv/params before connecting,
 // requires a mode-0600 regular file for --credentials-file, and forwards its object over the socket.
 void testDestinationCredentialsRequirePrivateFile() {
  QTemporaryDir d;QLocalServer server;server.setSocketOptions(QLocalServer::UserAccessOption);QVERIFY(server.listen(d.filePath("session.sock")));
  int connections=0;QJsonObject receivedParams;
  connect(&server,&QLocalServer::newConnection,this,[&]{++connections;auto* socket=server.nextPendingConnection();socket->setParent(&server);
   connect(socket,&QLocalSocket::readyRead,socket,[&,socket]{
    auto bytes=socket->property("req").toByteArray()+socket->readAll();socket->setProperty("req",bytes);if(!bytes.endsWith('\n'))return;
    const auto req=QJsonDocument::fromJson(bytes).object();receivedParams=req["params"].toObject();
    const auto reply=LocalServer::response(req["requestId"].toString(),{},{{"setupId","job-1"}});
    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact)+'\n');socket->disconnectFromServer();
   });
  });
  QProcess client;
  client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"setup.testDestination","{\"profileId\":\"p\",\"expectedRevision\":\"r\",\"credentials\":{\"accessKey\":\"a\",\"secretKey\":\"SYNTHETIC-ARGV-SECRET\"}}"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),1);
  auto out=client.readAllStandardOutput();auto resp=QJsonDocument::fromJson(out).object();
  QCOMPARE(resp["error"].toObject()["code"].toString(),QString("credentials_require_file"));
  QCOMPARE(connections,0);QVERIFY(!out.contains("SYNTHETIC-ARGV-SECRET"));

  const auto credPath=d.filePath("creds.json");
  {QFile f(credPath);QVERIFY(f.open(QIODevice::WriteOnly));f.write("{\"accessKey\":\"ak\",\"secretKey\":\"SYNTHETIC-FILE-SECRET\"}");}
  QVERIFY(QFile::setPermissions(credPath,QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup|QFile::ReadOther));
  client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"--credentials-file",credPath,"setup.testDestination","{\"profileId\":\"p\",\"expectedRevision\":\"r\"}"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),1);
  resp=QJsonDocument::fromJson(client.readAllStandardOutput()).object();
  QCOMPARE(resp["error"].toObject()["code"].toString(),QString("credentials_file"));QCOMPARE(connections,0);

  QVERIFY(QFile::setPermissions(credPath,QFile::ReadOwner|QFile::WriteOwner));
  client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"--credentials-file",credPath,"setup.testDestination","{\"profileId\":\"p\",\"expectedRevision\":\"r\"}"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),0);
  resp=QJsonDocument::fromJson(client.readAllStandardOutput()).object();
  QVERIFY(resp["ok"].toBool());QCOMPARE(connections,1);
  QCOMPARE(receivedParams["credentials"].toObject()["accessKey"].toString(),QString("ak"));
  QCOMPARE(receivedParams["credentials"].toObject()["secretKey"].toString(),QString("SYNTHETIC-FILE-SECRET"));
 }
 // #1105: the upload client tells a resident from before upload.files by this:
 // with no parameters, a method the resident lacks is unknown_method and one it
 // has is its own invalid_request. Builds before the feature answer the same way.
 // #2199: once the request reached the resident, a lost or broken reply leaves the
 // outcome unknown, so a script must not replay a mutation; a bare {"ok":true} is
 // not a success.
 void cliMarksOutcomeUnknownAfterTheRequestWasSent_data() {
  QTest::addColumn<QString>("variant");QTest::addColumn<QString>("expectedCode");
  QTest::newRow("closed")<<QString("closed")<<QString("transport_failed");
  QTest::newRow("bare-ok")<<QString("bare-ok")<<QString("invalid_response");
  QTest::newRow("ok-without-error")<<QString("ok-without-error")<<QString("invalid_response");
 }
 void cliMarksOutcomeUnknownAfterTheRequestWasSent() {
  QFETCH(QString,variant);QFETCH(QString,expectedCode);
  QTemporaryDir d;QLocalServer server;server.setSocketOptions(QLocalServer::UserAccessOption);QVERIFY(server.listen(d.filePath("session.sock")));int requests=0;
  connect(&server,&QLocalServer::newConnection,this,[&]{auto* socket=server.nextPendingConnection();socket->setParent(&server);
   connect(socket,&QLocalSocket::readyRead,socket,[&,socket]{
    auto bytes=socket->property("request").toByteArray()+socket->readAll();socket->setProperty("request",bytes);if(!bytes.endsWith('\n'))return;
    QObject::disconnect(socket,&QLocalSocket::readyRead,socket,nullptr);++requests;const auto id=QJsonDocument::fromJson(bytes).object()["requestId"].toString();
    QJsonObject response{{"schemaVersion",1},{"requestId",id},{"ok",true}};
    if(variant=="ok-without-error")response["result"]=QJsonObject{};
    if(variant!="closed")socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact)+'\n');
    socket->disconnectFromServer();
   });
  });
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.fullServerName(),"--request-id","sent-request","settings.patch","{}"});
  PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(requests,1);QCOMPARE(client.exitCode(),1);
  const auto response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QVERIFY(!response["ok"].toBool());QCOMPARE(response["requestId"].toString(),QString("sent-request"));
  QCOMPARE(response["error"].toObject()["code"].toString(),expectedCode);QVERIFY(response["error"].toObject()["details"].toObject()["outcomeUnknown"].toBool());
 }
 void realClientAndMalformedProtocol() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);HistoryService history(ops);LocalServer server(settings,ops,history);QVERIFY(server.listen(d.filePath("runtime")));PUTGD_TRY_VERIFY(ops.ready());
  QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"--request-id","fixture-request","capabilities"});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);QCOMPARE(client.exitCode(),0);auto response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QCOMPARE(response["schemaVersion"].toInt(),1);QCOMPARE(response["requestId"].toString(),QString("fixture-request"));QVERIFY(response["ok"].toBool());QVERIFY(client.readAllStandardError().isEmpty());
  client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"action.invoke","{\"action\":\"clipboard\"}"});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QVERIFY(response["ok"].toBool());const auto id=response["result"].toObject()["operationId"].toString();QVERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(source.copies,1);client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"operation.inspect",QString("{\"id\":\"%1\"}").arg(id)});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QCOMPARE(response["result"].toObject()["id"].toString(),id);
  auto malformed=raw(server.socketPath(),"{broken\n");QCOMPARE(malformed["error"].toObject()["code"].toString(),QString("invalid_json"));QJsonObject request{{"schemaVersion",99},{"requestId","fixture-id"},{"session",server.socketPath()},{"method","capabilities"},{"params",QJsonObject{}}};auto invalid=raw(server.socketPath(),QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n');QCOMPARE(invalid["error"].toObject()["code"].toString(),QString("unsupported_version"));request["schemaVersion"]=1;request["session"]="wrong-session";invalid=raw(server.socketPath(),QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n');QCOMPARE(invalid["error"].toObject()["code"].toString(),QString("wrong_session"));invalid=raw(server.socketPath(),QByteArray(1024*1024+1,' ')+'\n');QCOMPARE(invalid["error"].toObject()["code"].toString(),QString("request_too_large"));
#ifdef Q_OS_UNIX
  const auto permissions=QFile::permissions(server.socketPath());QVERIFY(!(permissions&(QFile::ReadGroup|QFile::WriteGroup|QFile::ReadOther|QFile::WriteOther)));const auto dirPermissions=QFile::permissions(d.filePath("runtime"));QVERIFY(!(dirPermissions&(QFile::ReadGroup|QFile::WriteGroup|QFile::ReadOther|QFile::WriteOther)));
#endif
  LocalServer second(settings,ops,history);QCOMPARE(second.listen(d.filePath("runtime")).error.code,QString("session_running"));
 }
 void settingsTransportAndRedactedDiagnostics() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;OperationService ops(d.filePath("data"),settings,registry,source);HistoryService history(ops);LocalServer server(settings,ops,history);QVERIFY(server.listen(d.filePath("runtime")));PUTGD_TRY_VERIFY(ops.ready());const auto revision=settings.revision();QProcess client;client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"settings.patch",QString("{\"patch\":{\"preferences\":{\"notifications\":false}},\"expectedRevision\":\"%1\"}").arg(revision)});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);auto response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QVERIFY(response["ok"].toBool());QVERIFY(!settings.snapshot().notifications);client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"settings.patch",QString("{\"patch\":{},\"expectedRevision\":\"%1\"}").arg(revision)});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);response=QJsonDocument::fromJson(client.readAllStandardOutput()).object();QCOMPARE(response["error"].toObject()["code"].toString(),QString("config_conflict"));client.start(PUTGD_CLI_PATH,{"--socket",server.socketPath(),"diagnostics"});PUTGD_TRY_COMPARE(client.state(),QProcess::NotRunning);const auto bytes=client.readAllStandardOutput();QVERIFY(!bytes.contains("credentials"));QVERIFY(!bytes.contains("synthetic source"));QVERIFY(!bytes.contains("config.json"));QCOMPARE(source.reads,0);QCOMPARE(source.copies,0);
 }
};
QTEST_GUILESS_MAIN(CliContract)
#include "test_cli.moc"
