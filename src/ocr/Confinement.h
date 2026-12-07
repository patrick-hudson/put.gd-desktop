#pragma once
#include <QList>
#include <QString>
#include <QStringList>

// putgd-ocr's confinement (#1428 decision 2), installed at the top of main
// before any input is read. System calls only: no libseccomp, no liblandlock.
namespace putgd::ocr {
struct Confinement {
 QStringList readable;          // directories and files the helper may read; missing ones are skipped
 QList<int> readableFds;        // already-opened validated descriptors granted directly without re-resolving paths
 qint64 dataBytes=0;            // RLIMIT_DATA: private writable memory, not the address space
 int cpuSeconds=0;              // RLIMIT_CPU
 qint64 fileBytes=0;            // RLIMIT_FSIZE: the output cap
 int descriptors=32;            // RLIMIT_NOFILE
};
// The Landlock ABI the kernel offers, 0 without Landlock.
int landlockAbi();
// Sanitizer builds skip the memory limit, the dumpable setting and the ptrace
// kill, which the sanitizers need; confinement tests run on unsanitized builds.
bool sanitizedBuild();
// The read-only set every job gets: system libraries, the lib and share/putgd
// directories under the helper's own installation prefix (the AppImage mount;
// never the prefix itself, nor one that is / or a home directory),
// /proc/self, the CPU entries OpenMP reads, plus the language data directories.
QStringList readableDirectories(const QStringList& languageDirectories);
// The language directories Landlock may grant, each resolved: none that
// resolves to / or the home directory or above it, and none that reaches into
// the home directory through a symlink below it (a user tessdata symlinked
// elsewhere). The engine reads only these.
QStringList safeLanguageDirectories(const QStringList& directories);
// Opens and validates a PaddleOCR model directory (#2364) by walking each path
// component with O_DIRECTORY|O_NOFOLLOW (rejecting intermediate and leaf
// symlinks while preserving Atomic Linux's home-directory alias), enforcing
// owner/private permissions on both the parent and leaf directories (Sol S3),
// and checking /proc/self/fd against "/" and the user's home directory. When
// `readerLockFd` is non-null, also acquires a shared flock (`LOCK_SH`) on
// `<parent>/.putgd-<leaf>.read.lock` BEFORE opening `<leaf>` so concurrent
// atomic pack replacement never unlinks files out from under an in-progress
// reader (Sol S2). Returns an owned directory descriptor (caller must close)
// and writes its canonical path to canonicalPath, or returns -1 when invalid.
int openSafeModelDirectory(const QString& directory,QString& canonicalPath,int* readerLockFd=nullptr);
// Convenience wrapper over openSafeModelDirectory() returning the canonical
// path, or empty when invalid.
QString safeModelDirectory(const QString& directory);
// No new privileges, not dumpable, the resource limits, Landlock (ABI 3 or
// later; at ABI 4 TCP is denied, at ABI 6 signals to and abstract sockets of
// other processes are scoped out) and the seccomp deny-list on every thread.
// Any part that fails returns false with the part's name in failed; the job
// then fails with helper_sandbox_unavailable.
bool confine(const Confinement& confinement,QString& failed,int& abi);
// Lowers RLIMIT_DATA once the job's languages are known. Never raises it.
bool lowerDataLimit(qint64 bytes);
}
