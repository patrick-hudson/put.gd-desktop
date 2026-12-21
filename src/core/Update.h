#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QUrl>
#include <optional>
namespace putgd {
// Update checks (#293). The resident runs `putgd-cli --check-update CHANNEL` at
// most once a day; that child fetches the static feed and compares versions
// here, so the resident itself never loads a TLS backend. Nothing in this file
// performs IO.
namespace update {
// Which published package this build is: ubuntu24.04, ubuntu26.04, debian13,
// fedora44, fedora45, archlinux, appimage, nix; empty for a build no package job made.
QString packageTarget();
// False when the build was configured with PUTGD_UPDATE_CHECK=OFF.
bool checkBuilt();

struct Build {
 QString version;
 QString kind;    // stable, candidate, nightly or none (see ReleaseLink)
 QString channel; // the feed the build follows: stable (also candidates), nightly, or empty
 QString target;
 bool supported=false;
 QString reason;  // why checks are off: disabled_at_build, nix_managed, no_package, development_build
 QJsonObject toJson() const;
};
// target and built default to this build's compiled values.
Build build(const QJsonObject& manifest);
Build build(const QJsonObject& manifest,const QString& target,bool built);

// Release versions (parseReleaseVersion): YY.MDD.N and YY.MDD.N-nightly, which
// sort by date, then commit count, a nightly before the stable release of one
// YY.MDD.N; and the pre-#373 0.Y.Z, 0.Y.Z-rc.N and 0.Y.Z-nightly.N, which sort
// before them. Returns nullopt when either is not a release version.
std::optional<int> compareVersions(const QString& left,const QString& right);

// https://app.put.gd/update/v1/<channel>.json. PUTGD_UPDATE_FEED_URL replaces
// the https://app.put.gd/update/v1/ prefix, for tests and the lab: an https URL,
// or http only on a loopback address.
QUrl feedUrl(const QString& channel,Error&);
// defaultBase plus path, or the base the environment variable names instead:
// an https URL, or http only on a loopback address, with no query, fragment
// or user information. Sets error (with code) when the result is not that.
QUrl located(const char* variable,const QString& defaultBase,const QString& path,const QString& code,Error& error);
// One file of release TAG (#293 phase 3): the GitHub release download
// for the original or putgd owner selected by evaluate()'s downloadUrl,
// or the signer's copy at https://pkg.put.gd/releases/<tag>/<name>, whose URL
// does not redirect. PUTGD_UPDATE_RELEASE_URL and PUTGD_UPDATE_MIRROR_URL
// replace those prefixes for tests and the lab, with feedUrl's rules.
QUrl releaseFileUrl(const QString& tag,const QString& name,Error&,const QString& downloadUrl={});
QUrl mirrorFileUrl(const QString& tag,const QString& name,Error&);

// Validates feed contract v1 and compares it with the build. The result is
// {channel, current, latest, tag, publishedAt, notesUrl, downloadUrl, asset,
// updateAvailable}; latest, the URLs and asset are null when the channel has
// no release. asset is {name, size, sha256 (when the feed has it)} of this
// build's own package on the project's release, else null. Links the feed names must stay on the project's GitHub releases or
// app.put.gd, since phase 1 feeds are not signed.
QJsonObject evaluate(const QByteArray& feed,const Build&,const QString& channel,Error&);
// The update information an AppImage switched from channel FROM to TO must
// embed (#344): the running image's own, with its channel permalink
// …/dl/FROM/appimage.zsync turned into …/dl/TO/appimage.zsync and nothing else
// changed. Empty when the running image doesn't follow FROM's permalink.
QString switchedUpdateInformation(const QString& information,const QString& from,const QString& to);
}
}
