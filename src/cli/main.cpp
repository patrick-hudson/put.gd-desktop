#include <cstring>
#include "OcrModelDownload.h"
#include "UpdateCheck.h"
#include "UpdateInstall.h"
#include "EncryptCommands.h"
#include "SessionRequest.h"
#include "encrypt/EncryptJobMain.h"
#include "core/BuildInfo.h"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <cstdio>
// Share as one page (#2179):
//   putgd-cli page share ID[:CAPTION]... [--title T] [--profile ID] [--encrypt [--passphrase-file F]]
//       page.share with these History items, in this order. Each argument splits at its first ':'
//       (History IDs never hold one), so a caption may; ID: alone has no caption. Sensitive text a
//       check finds waits for operation.decide (sensitiveText report), as upload does for agents.
//       --encrypt encrypts the page (with the passphrase in F, one line, when given) whatever the
//       destination's Encrypted links setting says.
//   putgd-cli page inspect ID
//       page.inspect: a shared page's title, items with their captions, encryption and sizes.
// Each prints one JSON line.
namespace {
constexpr auto pageUsage="Usage: putgd-cli page share ID[:CAPTION]... [--title T] [--profile ID] [--encrypt [--passphrase-file FILE]], or putgd-cli page inspect ID";
int runPageCommand(int argc,char** argv) {
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");QCoreApplication::setApplicationVersion(putgd::buildVersion());
 QCommandLineParser parser;parser.setApplicationDescription("Share History items as one album, or read a shared album");parser.addHelpOption();
 parser.addOption({"title","page share: the album's title (one line, at most 120 characters)","text"});parser.addOption({"profile","page share: the destination (default: the capture destination)","id"});
 parser.addOption({"encrypt","page share: encrypt the album"});parser.addOption({"passphrase-file","page share --encrypt: a file holding the passphrase","file"});
 parser.addOption({"socket","Session socket path","path"});parser.addOption({"request-id","Correlation ID","id"});
 parser.addPositionalArgument("page","This command","page");parser.addPositionalArgument("command","share or inspect","share|inspect");
 parser.addPositionalArgument("items","share: History IDs in album order, each with an optional :CAPTION (split at the first ':'); inspect: one album's History ID","ID[:CAPTION]...");
 const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
 if(!parser.parse(app.arguments()))return putgd::cli::fail(id,"invalid_request",pageUsage);
 if(parser.isSet("help"))parser.showHelp(0);
 const auto requestId=parser.isSet("request-id")?parser.value("request-id"):id;
 const auto positional=parser.positionalArguments();const auto command=positional.value(1);
 const bool shareOptions=parser.isSet("title")||parser.isSet("profile")||parser.isSet("encrypt")||parser.isSet("passphrase-file");
 if(command=="inspect") {
  if(positional.size()!=3||shareOptions||positional[2].isEmpty())return putgd::cli::fail(requestId,"invalid_request",pageUsage);
  return putgd::cli::sendSessionRequest(parser.value("socket"),requestId,"page.inspect",{{"id",positional[2]}});
 }
 if(command!="share"||positional.size()<3)return putgd::cli::fail(requestId,"invalid_request",pageUsage);
 if(parser.isSet("passphrase-file")&&!parser.isSet("encrypt"))return putgd::cli::fail(requestId,"invalid_request","--passphrase-file needs --encrypt");
 QJsonArray items;
 for(const auto& argument:positional.mid(2)) {
  const auto colon=argument.indexOf(':');const auto historyId=colon<0?argument:argument.left(colon);
  if(historyId.isEmpty())return putgd::cli::fail(requestId,"invalid_request","Each item is a History ID, optionally followed by :CAPTION");
  QJsonObject item{{"historyId",historyId}};
  if(colon>=0&&colon+1<argument.size())item["caption"]=argument.mid(colon+1);
  items.append(item);
 }
 QJsonObject params{{"items",items},{"sensitiveText","report"}};
 if(parser.isSet("title"))params["title"]=parser.value("title");
 if(parser.isSet("profile"))params["profileId"]=parser.value("profile");
 if(parser.isSet("encrypt")) {
  QJsonObject encrypt{{"enabled",true}};
  putgd::Error error;const auto passphrase=putgd::cli::readPassphraseFile(parser.value("passphrase-file"),error);if(error)return putgd::cli::fail(requestId,error.code,error.message);
  if(!passphrase.isEmpty())encrypt["passphrase"]=passphrase;
  params["encrypt"]=encrypt;
 }
 return putgd::cli::sendSessionRequest(parser.value("socket"),requestId,"page.share",params);
}
}
int main(int argc,char** argv) {
 if(argc==2&&std::strcmp(argv[1],"--version-json")==0){
  std::printf("%s\n",putgd::buildManifestJson());return 0;
 }
 if(putgd::isOcrModelDownloadMode(argc,argv))return putgd::runOcrModelDownloadMode(argc,argv);
 if(putgd::isInstallMode(argc,argv))return putgd::runInstallMode(argc,argv);
 if(putgd::isUpdateMode(argc,argv))return putgd::runUpdateMode(argc,argv);
 // Encrypted links (#2079): the resident's encrypting helper, and open, upload and the Test probe.
 if(putgd::encrypt::isEncryptJob(argc,argv))return putgd::encrypt::runEncryptJob();
 if(putgd::cli::isEncryptCommand(argc,argv))return putgd::cli::runEncryptCommand(argc,argv);
 if(argc>=2&&std::strcmp(argv[1],"page")==0)return runPageCommand(argc,argv);
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");QCoreApplication::setApplicationVersion(putgd::buildVersion());
 QCommandLineParser parser;parser.addOption({"params-stdin","Read the JSON parameter object from standard input"});parser.setApplicationDescription("JSON client for the resident put.gd session");parser.addHelpOption();parser.addVersionOption();parser.addOption({"socket","Session socket path","path"});parser.addOption({"request-id","Correlation ID","id"});
 // diagnostics.bundle options (#74); the same fields as its JSON parameters.
 parser.addOption({"operation","diagnostics.bundle: package one operation","id"});parser.addOption({"since","diagnostics.bundle: failures and logs from this long ago (1m to 365d, default 7d)","duration"});
 parser.addOption({"include-names","diagnostics.bundle: keep file names, object keys and URLs instead of hashes"});parser.addOption({"output","diagnostics.bundle: a .zip path or an existing folder (default: <archive>/diagnostics)","path"});
 parser.addOption({"upload","diagnostics.bundle: also upload the saved package to a working destination and return its link"});parser.addOption({"profile","diagnostics.bundle --upload: the destination (default: the capture destination)","id"});
 parser.addOption({"copy-link","diagnostics.bundle --upload: also copy the link to the clipboard"});parser.addOption({"false-alarm-reports","diagnostics.bundle: also include the false-alarm reports, which hold unredacted pictures of the screen and the text read from them"});parser.addPositionalArgument("method","Versioned session method");parser.addPositionalArgument("params","JSON parameter object (default {})","[params]");parser.process(app);
 const auto args=parser.positionalArguments();const auto id=parser.isSet("request-id")?parser.value("request-id"):QUuid::createUuid().toString(QUuid::WithoutBraces);
 auto error=[&](QString code,QString message) {return putgd::cli::fail(id,code,message);};
 if(args.size()<1||args.size()>2)return error("invalid_request","Supply a method and optional JSON parameter object");
 if(args[0]=="setup.storeCredentials"||args[0]=="setup.storeSharePassword"||args[0]=="setup.storeEncryptPassphrase")return error("credentials_require_settings","Enter credentials in Destinations.");
 if(args[0]=="setup.revealCredentialSecret")return error("credentials_require_settings","View credentials in Destinations.");
 // The error log's entries come from put.gd itself; its own windows add theirs (#1753).
 if(args[0]=="errors.record")return error("invalid_request","errors.record is for put.gd's own windows; read the log with errors.list.");
 if(parser.isSet("params-stdin")&&args.size()==2)return error("invalid_request","Do not combine --params-stdin with positional parameters");
 QByteArray bytes=args.size()==2?args[1].toUtf8():QByteArray("{}");
 if(parser.isSet("params-stdin")){bytes.clear();char chunk[8192];while(const auto count=std::fread(chunk,1,sizeof(chunk),stdin)){bytes.append(chunk,qsizetype(count));if(bytes.size()>1024*1024)break;}if(std::ferror(stdin))return error("invalid_request","Cannot read JSON parameters from standard input");}
 if(bytes.size()>1024*1024)return error("request_too_large","Request exceeds 1 MB.");
 QJsonParseError parseError;auto params=QJsonDocument::fromJson(bytes,&parseError);if(parseError.error!=QJsonParseError::NoError||!params.isObject())return error("invalid_json","Parameters must be a JSON object");
 const bool bundleOptions=parser.isSet("operation")||parser.isSet("since")||parser.isSet("include-names")||parser.isSet("output")||parser.isSet("upload")||parser.isSet("profile")||parser.isSet("copy-link")||parser.isSet("false-alarm-reports");
 if(bundleOptions) {
  if(args[0]!="diagnostics.bundle"||args.size()==2||parser.isSet("params-stdin"))return error("invalid_request","--operation, --since, --include-names, --output, --upload, --profile, --copy-link and --false-alarm-reports belong to diagnostics.bundle without a JSON parameter object");
  if((parser.isSet("profile")||parser.isSet("copy-link"))&&!parser.isSet("upload"))return error("invalid_request","--profile and --copy-link need --upload");
  QJsonObject options;
  if(parser.isSet("operation"))options["operation"]=parser.value("operation");
  if(parser.isSet("since"))options["since"]=parser.value("since");
  if(parser.isSet("include-names"))options["includeNames"]=true;
  if(parser.isSet("upload"))options["upload"]=true;
  if(parser.isSet("profile"))options["profileId"]=parser.value("profile");
  if(parser.isSet("copy-link"))options["copyLink"]=true;
  if(parser.isSet("false-alarm-reports"))options["falseAlarmReports"]=true;
  // The resident has its own working folder: send an absolute path.
  if(parser.isSet("output"))options["output"]=QDir::cleanPath(QDir::current().absoluteFilePath(parser.value("output")));
  params=QJsonDocument(options);
 }
 // settings.importUploader (#1361): the resident reads the .sxcu file itself and has
 // its own working folder, so a relative path is resolved here. The file's contents
 // never pass through this process.
 if(args[0]=="settings.importUploader"&&params.object()["path"].isString()&&!params.object()["path"].toString().isEmpty()) {
  auto object=params.object();object["path"]=QDir::cleanPath(QDir::current().absoluteFilePath(object["path"].toString()));params=QJsonDocument(object);
 }
 return putgd::cli::sendSessionRequest(parser.value("socket"),id,args[0],params.object());
}
