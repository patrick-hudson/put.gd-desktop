#include "core/SystemUpdates.h"
#include "core/Update.h"
#include "core/VersionCount.h"
// Compiled alone so changing PUTGD_PACKAGE_TARGET, PUTGD_UPDATE_CHECK or
// PUTGD_PACKAGE_REPOSITORY_URL or PUTGD_VERSION_COUNT rebuilds only this file (#293).
namespace putgd::update {
QString packageTarget() {return QStringLiteral(PUTGD_PACKAGE_TARGET_NAME);}
bool checkBuilt() {return PUTGD_UPDATE_CHECK_BUILT;}
QString packageRepository() {return QStringLiteral(PUTGD_PACKAGE_REPOSITORY);}
}
namespace putgd::version_count {
bool built() {return PUTGD_VERSION_COUNT_BUILT;}
}
