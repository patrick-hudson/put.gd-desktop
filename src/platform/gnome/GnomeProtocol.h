#pragma once
#include "core/ClipboardPayload.h"
namespace putgd::gnome {
constexpr int protocolVersion=1;
// The "version" of the packaged integrations/gnome/metadata.json (read by CMake).
// GNOME Shell keeps running the extension it loaded at login, so an older loaded
// version can still provide operations whose protocols are compatible.
constexpr int extensionVersion=PUTGD_GNOME_EXTENSION_VERSION;
// The GNOME Shell majors the packaged metadata.json declares in "shell-version" (read by
// CMake): Shell refuses to load the extension on any other, so setup and Hello check them.
constexpr int shellMajors[]={PUTGD_GNOME_SHELL_MAJORS};
constexpr bool supportedShellMajor(int major){
 for(const int supported:shellMajors)if(supported==major)return true;
 return false;
}
constexpr int chunkBytes=65536;
// Metadata and bytes are untrusted even when received from the authenticated helper.
PayloadResult decodeTransfer(const QJsonObject& metadata,const QByteArray& bytes,
                             const QString& requestId,const ResourceLimits& limits);
}
