#include <QScopeGuard>
#include "platform/wayland/SurfaceVisibility.h"
#include "platform/wayland/CaptureConnection.h"
#include <wayland-client.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>
// The Budgie adapter's lock-screen refusal (#1385) and the shared Wayland
// capture's visibility witness against a real headless labwc (#1275):
// WLR_BACKENDS=headless WLR_RENDERER=pixman, two outputs, and a real
// ext-session-lock client. Nothing behind a lock screen is ever captured, and
// the witness never answers from another compositor than the one captured.
// Skips when labwc is not installed, or older than 0.9.0: capture needs
// ext-image-copy-capture-v1, which labwc first offers in 0.9.0 (labwc NEWS.md,
// #2740). An unreadable version runs the test as before.
#include "platform/budgie/BudgieSourceAdapter.h"
#include "platform/wayland/ImageCopyCapture.h"
#include "platform/wayland/WaylandOutputs.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QRegularExpression>
#include <QVersionNumber>
#include <QtTest>
#include "fixtures/Waits.h"

namespace putgd {
struct BudgieCaptureTestAccess {
 static void visibility(BudgieSourceAdapter& adapter,std::function<void(std::function<void(bool)>)> query){adapter.visibilityQuery_=std::move(query);}
 static void query(BudgieSourceAdapter& adapter,std::function<void(bool)> reply){querySurfaceVisible(&adapter,adapter.capture_.connection(),std::move(reply));}
};
}
using namespace putgd;
namespace {
template<typename T> bool waitFor(T condition,int ms=10000){return putgd::test::waitFor(std::move(condition),ms);}
// "labwc 0.9.3 (+xwayland ...)"; null when the version can't be read.
QVersionNumber labwcVersion(const QString& program){
 QProcess process;process.setProcessChannelMode(QProcess::MergedChannels);process.start(program,{"--version"});
 if(!process.waitForFinished(5000)){process.kill();process.waitForFinished(1000);return {};}
 const auto match=QRegularExpression(QStringLiteral("labwc\\s+v?(\\d+\\.\\d+(?:\\.\\d+)?)")).match(QString::fromUtf8(process.readAll()));
 return match.hasMatch()?QVersionNumber::fromString(match.captured(1)):QVersionNumber{};
}
// One client's connection to labwc, passed through unchanged except that its
// data-control devices never hear that the selection became empty. Hyprland
// 0.56 sends no such event when the owner of the selection quits, and
// putgd-clipboard-keeper must not depend on it.
class SilentClearProxy {
 QString upstream_,path_;int listen_=-1,wake_[2]{-1,-1};std::thread thread_;
 std::atomic_int selections_{0},hidden_{0};
 // Request-side bookkeeping, on the proxy's thread only.
 quint32 registry_=0;QSet<quint32> managers_,devices_;
 static quint32 word(const QByteArray& message,int at){quint32 value=0;std::memcpy(&value,message.constData()+at,sizeof value);return value;}
 void noteRequest(quint32 id,quint32 opcode,const QByteArray& message){
  if(id==1&&opcode==1&&message.size()>=12)registry_=word(message,8); // wl_display.get_registry
  else if(id==registry_&&opcode==0&&message.size()>=16){ // wl_registry.bind(name, interface, version, id)
   const auto length=int(word(message,12));const int padded=(length+3)&~3;if(message.size()<16+padded+8)return;
   const auto interface=QByteArray(message.constData()+16,std::max(0,length-1));
   if(interface=="ext_data_control_manager_v1"||interface=="zwlr_data_control_manager_v1")managers_.insert(word(message,16+padded+4));
  }
  else if(managers_.contains(id)&&opcode==1&&message.size()>=12)devices_.insert(word(message,8)); // get_data_device
  else if(devices_.contains(id)&&opcode==1)devices_.remove(id); // destroy
 }
 bool keepEvent(quint32 id,quint32 opcode,const QByteArray& message){
  if(!devices_.contains(id)||opcode!=1||message.size()!=12)return true; // only selection(offer)
  if(word(message,8)==0){++hidden_;return false;}
  ++selections_;return true;
 }
 static bool sendAll(int fd,const QByteArray& data,std::vector<int>& fds){
  qsizetype sent=0;
  while(sent<data.size()){
   iovec io{const_cast<char*>(data.constData()+sent),size_t(data.size()-sent)};msghdr m{};m.msg_iov=&io;m.msg_iovlen=1;
   std::vector<char> control;
   if(!fds.empty()){control.assign(CMSG_SPACE(sizeof(int)*fds.size()),0);m.msg_control=control.data();m.msg_controllen=control.size();
    auto* header=CMSG_FIRSTHDR(&m);header->cmsg_level=SOL_SOCKET;header->cmsg_type=SCM_RIGHTS;header->cmsg_len=CMSG_LEN(sizeof(int)*fds.size());std::memcpy(CMSG_DATA(header),fds.data(),sizeof(int)*fds.size());}
   const auto written=::sendmsg(fd,&m,MSG_NOSIGNAL);
   if(written<0&&errno==EINTR)continue;
   if(written<=0)return false;
   for(const int passed:fds)::close(passed);
   fds.clear();sent+=written;
  }
  return true;
 }
 // Reads what is there, then forwards each whole message that is kept, with any descriptors.
 bool pump(int from,int to,QByteArray& buffer,std::vector<int>& fds,bool events){
  char data[4096];alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int)*28)];
  iovec io{data,sizeof data};msghdr m{};m.msg_iov=&io;m.msg_iovlen=1;m.msg_control=control;m.msg_controllen=sizeof control;
  const auto got=::recvmsg(from,&m,MSG_CMSG_CLOEXEC);
  if(got<=0)return false;
  for(auto* header=CMSG_FIRSTHDR(&m);header;header=CMSG_NXTHDR(&m,header))if(header->cmsg_level==SOL_SOCKET&&header->cmsg_type==SCM_RIGHTS){
   const auto count=(header->cmsg_len-CMSG_LEN(0))/sizeof(int);const auto* passed=reinterpret_cast<const int*>(CMSG_DATA(header));fds.insert(fds.end(),passed,passed+count);}
  buffer.append(data,got);
  QByteArray out;
  while(buffer.size()>=8){
   const auto id=word(buffer,0),header=word(buffer,4);const int size=int(header>>16);
   if(size<8)return false;
   if(buffer.size()<size)break;
   const auto message=buffer.left(size);buffer.remove(0,size);
   if(events?keepEvent(id,header&0xffff,message):(noteRequest(id,header&0xffff,message),true))out+=message;
  }
  return out.isEmpty()||sendAll(to,out,fds);
 }
 void run(){
  pollfd waiting[2]{{listen_,POLLIN,0},{wake_[0],POLLIN,0}};
  if(::poll(waiting,2,-1)<=0||!(waiting[0].revents&POLLIN))return;
  const int client=::accept4(listen_,nullptr,nullptr,SOCK_CLOEXEC);
  const int server=::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
  sockaddr_un address{};address.sun_family=AF_UNIX;const auto path=upstream_.toLocal8Bit();std::memcpy(address.sun_path,path.constData(),size_t(path.size()));
  if(client>=0&&server>=0&&::connect(server,reinterpret_cast<sockaddr*>(&address),sizeof address)==0){
   QByteArray requests,events;std::vector<int> requestFds,eventFds;
   for(;;){
    pollfd ready[3]{{client,POLLIN,0},{server,POLLIN,0},{wake_[0],POLLIN,0}};
    if(::poll(ready,3,-1)<0){if(errno==EINTR)continue;break;}
    if(ready[2].revents)break;
    if(ready[0].revents&&!pump(client,server,requests,requestFds,false))break;
    if(ready[1].revents&&!pump(server,client,events,eventFds,true))break;
   }
   for(const int fd:requestFds)::close(fd);
   for(const int fd:eventFds)::close(fd);
  }
  if(client>=0)::close(client);
  if(server>=0)::close(server);
 }
public:
 SilentClearProxy(QString upstream,QString path):upstream_(std::move(upstream)),path_(std::move(path)){}
 ~SilentClearProxy(){
  if(thread_.joinable()){const char byte=0;(void)!::write(wake_[1],&byte,1);thread_.join();}
  for(const int fd:{listen_,wake_[0],wake_[1]})if(fd>=0)::close(fd);
  if(!path_.isEmpty())QFile::remove(path_);
 }
 bool start(){
  sockaddr_un address{};address.sun_family=AF_UNIX;const auto path=path_.toLocal8Bit();
  if(path.size()>=qsizetype(sizeof address.sun_path)||upstream_.toLocal8Bit().size()>=qsizetype(sizeof address.sun_path))return false;
  std::memcpy(address.sun_path,path.constData(),size_t(path.size()));
  listen_=::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
  if(listen_<0||::bind(listen_,reinterpret_cast<sockaddr*>(&address),sizeof address)<0||::listen(listen_,1)<0||::pipe2(wake_,O_CLOEXEC)<0)return false;
  thread_=std::thread([this]{run();});return true;
 }
 // Selections with an offer the client was told of, and the empty ones it wasn't.
 int selections()const{return selections_.load();}
 int hidden()const{return hidden_.load();}
};
}
class BudgieLabwcTest:public QObject {
 Q_OBJECT
 QTemporaryDir runtime_{QStringLiteral("/tmp/pgl-XXXXXX")};QString config_;
 QProcess labwc_;QString labwcProgram_,wlCopy_,wlPaste_;
 QList<CaptureFrame> layout_;
 // The keeper names itself; comm stays readable although it isn't dumpable.
 QList<int> keepersBefore_; // A real put.gd session on this machine may have its own.
 QList<int> keepers()const{
  QList<int> found;
  for(const auto& entry:QDir("/proc").entryList(QDir::Dirs)){bool numeric=false;const int pid=entry.toInt(&numeric);if(!numeric)continue;QFile comm("/proc/"+entry+"/comm");if(!comm.open(QIODevice::ReadOnly)||comm.readAll().trimmed()!="putgd-clipboard")continue;
   // CI's container has no init to reap it: an exited keeper stays listed as a zombie.
   QFile stat("/proc/"+entry+"/stat");const auto text=stat.open(QIODevice::ReadOnly)?stat.readAll():QByteArray();const auto end=text.lastIndexOf(')');if(end>=0&&text.mid(end+2,1)!="Z"&&!keepersBefore_.contains(pid))found.append(pid);}
  return found;
 }
 QByteArray paste(const QStringList& arguments={"--no-newline"}){QProcess paste;paste.start(wlPaste_,arguments);if(!waitFor([&]{return paste.state()==QProcess::NotRunning;},5000))return {};return paste.readAllStandardOutput();}
 void takeClipboard(const QString& text){QProcess copy;copy.start(wlCopy_,{text});QVERIFY(waitFor([&]{return copy.state()==QProcess::NotRunning;},5000));}
 void ownClipboard(BudgieSourceAdapter& adapter,const CopyPayload& payload){
  QVERIFY(waitFor([&]{return adapter.capabilities()["clipboard"].toObject()["available"].toBool();}));
  Error error;bool copied=false;adapter.copy(payload,[&](Error e){error=e;copied=true;});
  QVERIFY(waitFor([&]{return copied;}));QVERIFY2(!error,qPrintable(error.message));
 }
private slots:
 void initTestCase(){
  keepersBefore_=keepers();
  labwcProgram_=QStandardPaths::findExecutable("labwc");
  if(labwcProgram_.isEmpty())QSKIP("labwc is not installed");
  const QVersionNumber minimum(0,9,0);
  if(const auto version=labwcVersion(labwcProgram_);!version.isNull()&&version<minimum)
   QSKIP(qPrintable(QStringLiteral("labwc %1 is installed; this test needs %2 or later for ext-image-copy-capture-v1").arg(version.toString(),minimum.toString())));
  wlCopy_=QStandardPaths::findExecutable("wl-copy");wlPaste_=QStandardPaths::findExecutable("wl-paste");
  QVERIFY(runtime_.isValid());QFile::setPermissions(runtime_.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
  config_=runtime_.filePath("labwc");QDir().mkpath(config_);
  QFile rc(config_+"/rc.xml");QVERIFY(rc.open(QIODevice::WriteOnly));rc.write("<?xml version=\"1.0\"?>\n<labwc_config><core><decoration>server</decoration></core><keyboard></keyboard></labwc_config>\n");rc.close();
  auto environment=QProcessEnvironment::systemEnvironment();
  for(const auto& name:{"WAYLAND_DISPLAY","DISPLAY","XDG_CURRENT_DESKTOP"})environment.remove(name);
  environment.insert("XDG_RUNTIME_DIR",runtime_.path());environment.insert("WLR_BACKENDS","headless");environment.insert("WLR_RENDERER","pixman");
  environment.insert("WLR_HEADLESS_OUTPUTS","2");environment.insert("WLR_LIBINPUT_NO_DEVICES","1");
  labwc_.setProcessEnvironment(environment);labwc_.setProcessChannelMode(QProcess::MergedChannels);
  labwc_.start(labwcProgram_,{"-C",config_});QVERIFY(labwc_.waitForStarted(5000));
  QString socket;QVERIFY2(waitFor([&]{for(const auto& name:QDir(runtime_.path()).entryList({"wayland-*"},QDir::System)){if(!name.endsWith(".lock")){socket=name;return true;}}return false;}),labwc_.readAll().constData());
  qputenv("XDG_RUNTIME_DIR",runtime_.path().toUtf8());qputenv("WAYLAND_DISPLAY",socket.toUtf8());
  qputenv("XDG_SESSION_TYPE","wayland");qputenv("XDG_CURRENT_DESKTOP","Budgie");qunsetenv("QT_QPA_PLATFORM");
  WaylandOutputs outputs;QVERIFY(waitFor([&]{return outputs.layout().size()==2;}));layout_=outputs.layout();
 }
 void cleanupTestCase(){
  if(labwc_.state()!=QProcess::NotRunning){labwc_.terminate();if(!labwc_.waitForFinished(3000))labwc_.kill();}
 }
 void visibilityRefusesAFullConnectionBacklog(){
  QTemporaryDir directory("/tmp/pg-vis-XXXXXX");QVERIFY(directory.isValid());
  const auto path=directory.path()+"/display";QVERIFY(path.toUtf8().size()<=107);
  QProcess listener;listener.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{"--backlog",path});
  auto stop=qScopeGuard([&]{if(listener.state()!=QProcess::NotRunning){listener.terminate();listener.waitForFinished(3000);}});
  QVERIFY(listener.waitForStarted(3000));QVERIFY(waitFor([&]{return listener.readAllStandardOutput().contains("ready");}));
  const auto previous=qgetenv("WAYLAND_DISPLAY");auto restore=qScopeGuard([&]{qputenv("WAYLAND_DISPLAY",previous);});
  qputenv("WAYLAND_DISPLAY",path.toUtf8());
  CaptureConnection connection;bool done=false,visible=true;QObject context;
  querySurfaceVisible(&context,connection,[&](bool result){visible=result;done=true;});
  QVERIFY(waitFor([&]{return done;},1000));QVERIFY(!visible);
 }
 void visibilityUsesCaptureCompositor(){
  auto* inherited=wl_display_connect(nullptr);QVERIFY(inherited);
  auto disconnect=qScopeGuard([&]{wl_display_disconnect(inherited);});
  const auto display=qgetenv("WAYLAND_DISPLAY"),socket=qgetenv("WAYLAND_SOCKET");
  auto restore=qScopeGuard([&]{qputenv("WAYLAND_DISPLAY",display);if(socket.isNull())qunsetenv("WAYLAND_SOCKET");else qputenv("WAYLAND_SOCKET",socket);});
  qputenv("WAYLAND_SOCKET",QByteArray::number(wl_display_get_fd(inherited)));
  qputenv("WAYLAND_DISPLAY",runtime_.filePath("wrong-compositor").toUtf8());
  ImageCopyCapture capture;QVERIFY(waitFor([&]{return capture.outputsAvailable();}));
  bool done=false,visible=false;QObject context;
  querySurfaceVisible(&context,capture.connection(),[&](bool result){visible=result;done=true;});
  QVERIFY(waitFor([&]{return done;},5000));QVERIFY(visible);
  QImage image;Error error;done=false;
  capture.captureOutput(layout_.first().identity,ResourceLimits{},[&](QImage result,Error failure){image=std::move(result);error=std::move(failure);done=true;});
  QVERIFY(waitFor([&]{return done;}));QVERIFY2(!error,qPrintable(error.message));QVERIFY(!image.isNull());
 }
 void anonymousInheritedConnectionRefusesRatherThanProbingAnotherSession(){
  int sockets[2];QVERIFY(::socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets)==0);
  auto close=qScopeGuard([&]{::close(sockets[0]);::close(sockets[1]);});
  const auto previous=qgetenv("WAYLAND_SOCKET");auto restore=qScopeGuard([&]{if(previous.isNull())qunsetenv("WAYLAND_SOCKET");else qputenv("WAYLAND_SOCKET",previous);});
  qputenv("WAYLAND_SOCKET",QByteArray::number(sockets[0]));
  ImageCopyCapture capture;bool done=false,visible=true;QObject context;
  querySurfaceVisible(&context,capture.connection(),[&](bool result){visible=result;done=true;});
  QVERIFY(waitFor([&]{return done;},1000));QVERIFY(!visible);QVERIFY(!capture.outputsAvailable());
 }
 void captureConnectionReconnectsOnlyAfterPixelConnectionLoss_data(){QTest::addColumn<bool>("inherited");QTest::newRow("display path")<<false;QTest::newRow("inherited socket")<<true;}
 void captureConnectionReconnectsOnlyAfterPixelConnectionLoss(){
  QFETCH(bool,inherited);QTemporaryDir directory("/tmp/pg-peer-XXXXXX");QVERIFY(directory.isValid());
  const auto path=directory.filePath("display");QVERIFY(path.toUtf8().size()<=107);
  const auto display=qgetenv("WAYLAND_DISPLAY"),socket=qgetenv("WAYLAND_SOCKET");
  auto restore=qScopeGuard([&]{qputenv("WAYLAND_DISPLAY",display);if(socket.isNull())qunsetenv("WAYLAND_SOCKET");else qputenv("WAYLAND_SOCKET",socket);});
  qputenv("WAYLAND_DISPLAY",path.toUtf8());qunsetenv("WAYLAND_SOCKET");
  QProcess server;auto cleanup=qScopeGuard([&]{if(server.state()!=QProcess::NotRunning){server.terminate();server.waitForFinished(3000);}});
  const auto start=[&]{server.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{"--listen",path});return waitFor([&]{return server.readAllStandardOutput().contains("ready");},3000);};
  QVERIFY(start());CaptureConnection source;auto* original=source.connect();QVERIFY(original);
  if(inherited)qputenv("WAYLAND_SOCKET",QByteArray::number(wl_display_get_fd(original)));
  CaptureConnection connection;auto* first=connection.connect();QVERIFY(first);wl_display_disconnect(first);wl_display_disconnect(original);
  server.terminate();QVERIFY(server.waitForFinished(3000));QVERIFY(start());
  // A witness cannot silently change servers while capture still has its pin.
  auto* wrong=connection.connect();if(wrong)wl_display_disconnect(wrong);QVERIFY(!wrong);
  connection.disconnected();auto* restarted=connection.connect();
  if(restarted)wl_display_disconnect(restarted);
  QCOMPARE(restarted!=nullptr,!inherited);
 }
 void countdownLockQueryUsesVisibility(){
  BudgieSourceAdapter adapter;QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["desktop"].toObject()["available"].toBool();}));
  QProcess locker;auto cleanup=qScopeGuard([&]{if(locker.state()!=QProcess::NotRunning){locker.terminate();locker.waitForFinished(3000);}});
  locker.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{});QVERIFY(waitFor([&]{return locker.readAllStandardOutput().contains("locked");},5000));
  bool done=false,locked=false;adapter.sessionLocked([&](bool value){locked=value;done=true;});
  QVERIFY(waitFor([&]{return done;},5000));QVERIFY(locked);
  locker.terminate();QVERIFY(locker.waitForFinished(3000));done=false;
  adapter.sessionLocked([&](bool value){locked=value;done=true;});QVERIFY(waitFor([&]{return done;},5000));QVERIFY(!locked);
 }
 void lockDuringCopyIsRefused(){
  const QString action("desktop");BudgieSourceAdapter adapter;ImageCopyCapture probe;
  QVERIFY(waitFor([&]{return probe.outputsAvailable();}));
  QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["desktop"].toObject()["available"].toBool();}));
  QProcess locker;bool locked=false;int witnesses=0;
  auto cleanup=qScopeGuard([&]{if(locker.state()!=QProcess::NotRunning){locker.terminate();locker.waitForFinished(3000);}});
  BudgieCaptureTestAccess::visibility(adapter,[&](auto reply){
   const bool first=++witnesses==1;
   BudgieCaptureTestAccess::query(adapter,[&,first,reply=std::move(reply)](bool visible)mutable{
    if(first&&visible){
     // Deliver the successful pre-copy witness only after locking, forcing
     // the copy to overlap a lock. The second real witness must discard it.
     locker.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{});
     locked=waitFor([&]{return locker.readAllStandardOutput().contains("locked");},5000);
    }
    reply(visible);
   });
  });
  PayloadResult result;bool done=false;
  adapter.prepareAcquisition(action)(ResourceLimits{},[&](PayloadResult value){result=std::move(value);done=true;});
  QVERIFY(waitFor([&]{return done;},10000));QVERIFY(locked);
  QCOMPARE(result.error.code,QString("session_locked"));QVERIFY(result.payload.image.isNull());QCOMPARE(witnesses,2);
 }
 void lockedDesktopCaptureIsRefused(){
  BudgieSourceAdapter adapter;
  QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["desktop"].toObject()["available"].toBool();}));
  QProcess locker;locker.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{});
  auto cleanup=qScopeGuard([&]{if(locker.state()!=QProcess::NotRunning){locker.terminate();locker.waitForFinished(3000);}});
  QVERIFY(locker.waitForStarted(3000));
  QVERIFY(waitFor([&]{return locker.readAllStandardOutput().contains("locked");},5000));
  PayloadResult result;bool done=false;
  adapter.acquire("desktop",ResourceLimits{},[&](PayloadResult value){result=std::move(value);done=true;});
  QVERIFY(waitFor([&]{return done;},5000));
  QCOMPARE(result.error.code,QString("session_locked"));
  QVERIFY(result.payload.image.isNull());
 }
 // putgd-clipboard-keeper starts while the resident still owns the selection. On
 // Hyprland nothing then tells it that the resident has gone: it has to ask, or
 // the link copied before Quit is lost.
 void keeperTakesOverWhenNoEventSaysTheOwnerLeft(){
  if(wlCopy_.isEmpty()||wlPaste_.isEmpty())QSKIP("wl-clipboard is not installed");
  const auto keeper=QCoreApplication::applicationDirPath()+"/putgd-clipboard-keeper";
  if(!QFileInfo(keeper).isExecutable())QSKIP("putgd-clipboard-keeper is not built");
  SilentClearProxy proxy(runtime_.filePath(qEnvironmentVariable("WAYLAND_DISPLAY")),runtime_.filePath("wayland-silent"));QVERIFY(proxy.start());
  const QByteArray token="application/x-putgd-result-silentclear",link="https://put.gd/x/kept";
  // The resident's copy carries its token type; the owner quits later.
  QProcess owner;owner.start(wlCopy_,{"--foreground","--type",QString::fromLatin1(token),"owned"});
  auto stopOwner=qScopeGuard([&]{if(owner.state()!=QProcess::NotRunning){owner.kill();owner.waitForFinished(3000);}});
  QVERIFY(waitFor([&]{return paste({"--list-types"}).contains(token);},5000));
  // ClipboardKeeperFormat.h: magic, count, then name (with its NUL), zero, size, name, data.
  QTemporaryFile payload;QVERIFY(payload.open());QByteArray bytes("PUTGDCK1",8);
  const QList<QPair<QByteArray,QByteArray>> entries{{token,{}},{"text/plain;charset=utf-8",link},{"text/plain",link}};
  const quint32 count=quint32(entries.size());bytes.append(reinterpret_cast<const char*>(&count),sizeof count);
  for(const auto& [name,data]:entries){const quint32 sizes[2]{quint32(name.size()+1),0};const quint64 dataBytes=quint64(data.size());
   bytes.append(reinterpret_cast<const char*>(sizes),sizeof sizes).append(reinterpret_cast<const char*>(&dataBytes),sizeof dataBytes).append(name).append('\0').append(data);}
  QCOMPARE(payload.write(bytes),bytes.size());payload.close();
  QProcess kept;auto environment=QProcessEnvironment::systemEnvironment();environment.insert("WAYLAND_DISPLAY","wayland-silent");
  kept.setProcessEnvironment(environment);kept.setStandardInputFile(payload.fileName());kept.start(keeper,{});QVERIFY(kept.waitForStarted(5000));
  auto stopKeeper=qScopeGuard([&]{if(kept.state()!=QProcess::NotRunning){kept.kill();kept.waitForFinished(3000);}});
  // The keeper has been told of the owner's selection, so it waits for the owner to leave.
  QVERIFY(waitFor([&]{return proxy.selections()>0;},5000));
  owner.terminate();QVERIFY(owner.waitForFinished(5000));
  QVERIFY2(waitFor([&]{return paste()==link;},3000),"the keeper did not take over the selection its owner left");
  QVERIFY(proxy.hidden()>0); // labwc did announce the empty selection; the keeper never heard it.
  takeClipboard("copied after keeping");QVERIFY(waitFor([&]{return kept.state()==QProcess::NotRunning;},5000));
 }
 void nothingIsKeptWhenAnotherAppOwnsTheClipboard(){
  if(wlCopy_.isEmpty()||wlPaste_.isEmpty())QSKIP("wl-clipboard is not installed");
  {BudgieSourceAdapter adapter;ownClipboard(adapter,{"text","https://put.gd/x/replaced",{},{}});if(QTest::currentTestFailed())return;takeClipboard("copied later");QVERIFY(waitFor([&]{return paste()=="copied later";},5000));}
  PUTGD_VERIFY_STEADY(keepers().isEmpty(),1000);QCOMPARE(paste(),QByteArray("copied later"));
 }
};
QTEST_GUILESS_MAIN(BudgieLabwcTest)
#include "test_budgie_labwc.moc"
