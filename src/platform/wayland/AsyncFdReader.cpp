#include "AsyncFdReader.h"
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include "putgd/strings/platform.h"
namespace putgd {
AsyncFdReader::~AsyncFdReader(){if(fd_>=0)close(fd_);}
void AsyncFdReader::start(int fd,qint64 bound,int timeoutMs,Reply reply){
 cancel();fd_=fd;bound_=bound;reply_=std::move(reply);bytes_.clear();
 if(fd_<0||bound<0){finish({"transfer_fd",putgd::strings::platform::async_fd_reader::invalid_native_transfer_descriptor_bound(),{}});return;}
 const int flags=fcntl(fd_,F_GETFL);if(flags<0||fcntl(fd_,F_SETFL,flags|O_NONBLOCK)<0){finish({"transfer_fd",putgd::strings::platform::async_fd_reader::cannot_configure_nonblocking_native_transfer(),{}});return;}
 notifier_=new QSocketNotifier(fd_,QSocketNotifier::Read,this);connect(notifier_,&QSocketNotifier::activated,this,[this]{drain();});
 timer_.setSingleShot(true);timer_.disconnect(this);connect(&timer_,&QTimer::timeout,this,[this]{finish({"transfer_timeout",putgd::strings::platform::async_fd_reader::transfer_from_the_desktop_timed(),{}});});timer_.start(timeoutMs);
 QTimer::singleShot(0,this,[this]{drain();});
}
void AsyncFdReader::setBound(qint64 bound){bound_=bound;if(bytes_.size()>bound_)finish({"input_excessive",putgd::strings::platform::async_fd_reader::transfer_from_the_desktop_exceeded(),{}});}
void AsyncFdReader::cancel(){if(reply_)finish({"cancelled",putgd::strings::platform::async_fd_reader::native_transfer_cancelled(),{}});}
void AsyncFdReader::drain(){
 if(fd_<0)return;
 char buffer[65536];
 // Yield after a bounded chunk so a fast large transfer cannot monopolize Qt.
 for(int i=0;i<16;++i){const auto n=read(fd_,buffer,sizeof buffer);if(n>0){if(n>bound_-bytes_.size()){finish({"input_excessive",putgd::strings::platform::async_fd_reader::transfer_from_the_desktop_exceeded_2(),{}});return;}bytes_.append(buffer,n);}
 else if(n==0){finish();return;}else if(errno==EINTR){--i;continue;}else if(errno==EAGAIN||errno==EWOULDBLOCK)return;else{finish({"transfer_fd",putgd::strings::platform::async_fd_reader::native_transfer_descriptor_failed(),{}});return;}}
}
void AsyncFdReader::finish(Error error){
 timer_.stop();if(notifier_){notifier_->setEnabled(false);notifier_->deleteLater();notifier_=nullptr;}if(fd_>=0){close(fd_);fd_=-1;}
 auto reply=std::move(reply_);reply_={};auto bytes=error?QByteArray{}:std::move(bytes_);bytes_.clear();if(reply)reply(std::move(bytes),std::move(error));
}
}
