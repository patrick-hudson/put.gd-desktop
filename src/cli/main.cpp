#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <QFile>
#include "OcrModelDownload.h"
#include "UpdateCheck.h"
#include "VersionCountSend.h"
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
#include "putgd/strings/cli.h"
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
int runPageCommand(int argc,char** argv) {
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");QCoreApplication::setApplicationVersion(putgd::buildVersion());
 QCommandLineParser parser;parser.setApplicationDescription(putgd::strings::cli::main::share_history_items_as_one());parser.addHelpOption();
 parser.addOption({"title",putgd::strings::cli::main::page_share_the_albums_title(),"text"});parser.addOption({"profile",putgd::strings::cli::main::page_share_the_destination_the(),"id"});
 parser.addOption({"encrypt",putgd::strings::cli::main::page_share_encrypt_the_album()});parser.addOption({"passphrase-file",putgd::strings::cli::main::page_share_encrypt_a_file(),"file"});
 parser.addOption({"socket",putgd::strings::cli::main::session_socket_path(),"path"});parser.addOption({"request-id",putgd::strings::cli::main::correlation_id(),"id"});
 parser.addPositionalArgument("page",putgd::strings::cli::main::command(),"page");parser.addPositionalArgument("command",putgd::strings::cli::main::share_inspect(),"share|inspect");
 parser.addPositionalArgument("items",putgd::strings::cli::main::share_history_ids_in_album(),"ID[:CAPTION]...");
 const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
 if(!parser.parse(app.arguments()))return putgd::cli::fail(id,"invalid_request",putgd::strings::cli::main::page_usage());
 if(parser.isSet("help"))parser.showHelp(0);
 const auto requestId=parser.isSet("request-id")?parser.value("request-id"):id;
 const auto positional=parser.positionalArguments();const auto command=positional.value(1);
 const bool shareOptions=parser.isSet("title")||parser.isSet("profile")||parser.isSet("encrypt")||parser.isSet("passphrase-file");
 if(command=="inspect") {
  if(positional.size()!=3||shareOptions||positional[2].isEmpty())return putgd::cli::fail(requestId,"invalid_request",putgd::strings::cli::main::page_usage());
  return putgd::cli::sendSessionRequest(parser.value("socket"),requestId,"page.inspect",{{"id",positional[2]}});
 }
 if(command!="share"||positional.size()<3)return putgd::cli::fail(requestId,"invalid_request",putgd::strings::cli::main::page_usage());
 if(parser.isSet("passphrase-file")&&!parser.isSet("encrypt"))return putgd::cli::fail(requestId,"invalid_request",putgd::strings::cli::options::passphrase_requires_encrypt());
 QJsonArray items;
 for(const auto& argument:positional.mid(2)) {
  const auto colon=argument.indexOf(':');const auto historyId=colon<0?argument:argument.left(colon);
  if(historyId.isEmpty())return putgd::cli::fail(requestId,"invalid_request",putgd::strings::cli::main::each_item_is_a_history());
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
 if(putgd::isVersionCountMode(argc,argv))return putgd::runVersionCountMode(argc,argv);
 // Encrypted links (#2079): the resident's encrypting helper, and open, upload and the Test probe.
 if(putgd::encrypt::isEncryptJob(argc,argv))return putgd::encrypt::runEncryptJob();
 if(putgd::cli::isEncryptCommand(argc,argv))return putgd::cli::runEncryptCommand(argc,argv);
 if(argc>=2&&std::strcmp(argv[1],"page")==0)return runPageCommand(argc,argv);
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");QCoreApplication::setApplicationVersion(putgd::buildVersion());
 QCommandLineParser parser;parser.addOption({"key-file",putgd::strings::cli::shorteners::file(),"path"});parser.addOption({"credentials-file",putgd::strings::cli::main::credentials_file_option(),"path"});parser.addOption({"params-stdin",putgd::strings::cli::main::read_the_json_parameter_object()});parser.setApplicationDescription(putgd::strings::cli::main::json_client_the_resident_put());parser.addHelpOption();parser.addVersionOption();parser.addOption({"socket",putgd::strings::cli::main::session_socket_path(),"path"});parser.addOption({"request-id",putgd::strings::cli::main::correlation_id(),"id"});
 // diagnostics.bundle options (#74); the same fields as its JSON parameters.
 parser.addOption({"operation",putgd::strings::cli::main::diagnostics_bundle_package_one_operation(),"id"});parser.addOption({"since",putgd::strings::cli::main::diagnostics_bundle_failures_logs_from(),"duration"});
 parser.addOption({"include-names",putgd::strings::cli::main::diagnostics_bundle_keep_file_names()});parser.addOption({"output",putgd::strings::cli::main::diagnostics_bundle_a_zip_path(),"path"});
 parser.addOption({"upload",putgd::strings::cli::main::diagnostics_bundle_also_upload_the()});parser.addOption({"profile",putgd::strings::cli::main::diagnostics_bundle_upload_the_destination(),"id"});
 parser.addOption({"copy-link",putgd::strings::cli::main::diagnostics_bundle_upload_also_copy()});parser.addOption({"false-alarm-reports",putgd::strings::cli::main::diagnostics_bundle_also_include_the()});parser.addPositionalArgument("method",putgd::strings::cli::main::versioned_session_method());parser.addPositionalArgument("params",putgd::strings::cli::main::json_parameter_object(),"[params]");parser.process(app);
 const auto args=parser.positionalArguments();const auto id=parser.isSet("request-id")?parser.value("request-id"):QUuid::createUuid().toString(QUuid::WithoutBraces);
 auto error=[&](QString code,QString message) {return putgd::cli::fail(id,code,message);};
 if(args.size()<1||args.size()>2)return error("invalid_request",putgd::strings::cli::main::supply_a_method_optional_json());
 if(args[0]=="setup.storeCredentials"||args[0]=="setup.storeSharePassword"||args[0]=="setup.storeEncryptPassphrase")return error("credentials_require_settings",putgd::strings::cli::main::enter_credentials_in_destinations());
 if(args[0]=="setup.revealCredentialSecret")return error("credentials_require_settings",putgd::strings::cli::main::view_credentials_in_destinations());
 // The error log's entries come from put.gd itself; its own windows add theirs (#1753).
 if(args[0]=="errors.record")return error("invalid_request",putgd::strings::cli::main::errors_record_is_put_gds());
 if(parser.isSet("params-stdin")&&args.size()==2)return error("invalid_request",putgd::strings::cli::main::not_combine_params_with_positional());
 QByteArray bytes=args.size()==2?args[1].toUtf8():QByteArray("{}");
 if(parser.isSet("params-stdin")){bytes.clear();char chunk[8192];while(const auto count=std::fread(chunk,1,sizeof(chunk),stdin)){bytes.append(chunk,qsizetype(count));if(bytes.size()>1024*1024)break;}if(std::ferror(stdin))return error("invalid_request",putgd::strings::cli::main::cannot_read_json_parameters_from());}
 if(bytes.size()>1024*1024)return error("request_too_large",putgd::strings::cli::main::request_exceeds_1_mb());
 QJsonParseError parseError;auto params=QJsonDocument::fromJson(bytes,&parseError);if(parseError.error!=QJsonParseError::NoError||!params.isObject())return error("invalid_json",putgd::strings::cli::main::parameters_must_be_a_json());
 const bool shortenerTest=args[0]=="setup.testShortener";
 const bool destinationTest=args[0]=="setup.testDestination";
 if(destinationTest&&params.object().contains("credentials"))return error("credentials_require_file",putgd::strings::cli::main::test_credentials_require_file());
 if(parser.isSet("credentials-file")){
  if(!destinationTest)return error("invalid_request",putgd::strings::cli::main::credentials_file_only_test());
  const auto path=QFile::encodeName(parser.value("credentials-file"));
  QFile file;
  const int fd=::open(path.constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
  struct stat st{};
  if(fd<0||::fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&0077)||
     !file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){
   if(fd>=0)::close(fd);
   return error("credentials_file",putgd::strings::cli::main::credentials_file_private());
  }
  constexpr qint64 maxBytes=256*1024;
  auto raw=file.read(maxBytes+1);
  if(raw.isEmpty()||raw.size()>maxBytes){raw.fill(0);return error("credentials_file",putgd::strings::cli::main::credentials_file_json());}
  QJsonParseError credParse;const auto doc=QJsonDocument::fromJson(raw,&credParse);raw.fill(0);
  if(credParse.error!=QJsonParseError::NoError||!doc.isObject()||doc.object().isEmpty())
   return error("credentials_file",putgd::strings::cli::main::credentials_file_json());
  auto object=params.object();object["credentials"]=doc.object();params=QJsonDocument(object);
 }
 if(shortenerTest&&params.object().contains("input")){
  const auto input=params.object()["input"].toObject();
  if(input.size()!=1||!input["definition"].isObject())return error("invalid_request",putgd::strings::cli::shorteners::required());
 }
 if(parser.isSet("key-file")||args[0]=="setup.storeShortenerKey"){
  auto object=params.object();
  if((!shortenerTest&&args[0]!="setup.storeShortenerKey")||!parser.isSet("key-file")||object.size()!=(shortenerTest?3:2)||(shortenerTest&&!object.contains("input"))||!object["profileId"].isString()||!object["expectedRevision"].isString())
   return error("invalid_request",putgd::strings::cli::shorteners::required());
  const auto path=QFile::encodeName(parser.value("key-file"));
  QFile file;
  const int fd=::open(path.constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
  struct stat st{};
  if(fd<0||::fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&0077)||
     !file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){
   if(fd>=0)::close(fd);
   return error("shortener_key_file",putgd::strings::cli::shorteners::private_file());
  }
  auto raw=file.read(1027);
  if(raw.endsWith('\n'))raw.chop(1);
  if(raw.endsWith('\r'))raw.chop(1);
  if(raw.isEmpty()||raw.size()>1024||!std::all_of(raw.cbegin(),raw.cend(),[](char c){return c>=33&&c<=126;}))
   return error("shortener_key_file",putgd::strings::cli::shorteners::one_line());
  auto input=object.value("input").toObject();input["token"]=QString::fromLatin1(raw);raw.fill(0);
  object["input"]=input;
  params=QJsonDocument(object);
 }
 const bool bundleOptions=parser.isSet("operation")||parser.isSet("since")||parser.isSet("include-names")||parser.isSet("output")||parser.isSet("upload")||parser.isSet("profile")||parser.isSet("copy-link")||parser.isSet("false-alarm-reports");
 if(bundleOptions) {
  if(args[0]!="diagnostics.bundle"||args.size()==2||parser.isSet("params-stdin"))return error("invalid_request",putgd::strings::cli::main::operation_since_include_names_output());
  if((parser.isSet("profile")||parser.isSet("copy-link"))&&!parser.isSet("upload"))return error("invalid_request",putgd::strings::cli::main::profile_copy_link_need_upload());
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
