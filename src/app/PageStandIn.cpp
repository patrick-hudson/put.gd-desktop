// STAND-IN until the page core workstream (W1) lands: remove this file and its App.cmake entry on rebase.
#include "core/EncryptJob.h"
namespace putgd {
EncryptJob::PageResult EncryptJob::runPage(const QByteArray&,const QList<PageInput>&,const QString&,bool,const QString&,const QString&,Cancel) const {
 PageResult result;result.error={"encrypt_failed","Pages can't be built by this build of put.gd yet.",{}};return result;
}
}
