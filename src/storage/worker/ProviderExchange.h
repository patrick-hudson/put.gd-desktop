#pragma once
#include "core/StorageProvider.h"
#include <QStringList>
namespace putgd::worker {
struct ExchangePolicy {
    QString prefix, name, outputName, unknownCode, startMessage, stalledMessage, missingMessage;
    QStringList checkpointMethods;
    bool mutation = true;
    bool reclassifyOnError = false;
};
// Why a helper program did not start, for the advice its message gives. Installation: the
// program is not a regular executable file, so reinstalling put.gd is the fix. Temporary:
// the system ran short of something that frees up again (file descriptors, memory,
// processes), so trying again helps. Unclear: neither is known (a missing loader or
// library, a refused permission, or a reason Qt reported wrongly), so the advice names both.
enum class StartFailure { Installation, Temporary, Unclear };
// `reason` is QProcess::errorString() after a failed start: Qt usually writes the system's
// strerror() text into it, in this process's own locale. Only facts that cannot change
// meanwhile are used: the program file, and a shortage the reason names.
StartFailure classifyStartFailure(const QString& program, const QString& reason);
// What could not start, as the user knows it, for a start failure's message.
enum class StartSubject { UploadHelper, S3Support };
// The message for a helper that did not start: `installationMessage` for a broken
// installation, otherwise whether trying again helps, about `subject`. It never repeats
// Qt's reason, which belongs in the error details.
QString startFailureMessage(StartFailure, const QString& installationMessage,
                            StartSubject subject = StartSubject::UploadHelper);
// How a helper ended without confirming its request (#2028): it stopped responding, it
// exited without a final reply, or put.gd quit while it ran.
enum class Unconfirmed { Stalled, Exited, Quit };
// What to check before trying a change again: the bucket, the server, or the service itself
// (Dropbox, Imgur...), which `service` then names.
enum class Place { Bucket, Server, Service };
// The whole message for the `helper` (as users know it, such as "Backblaze B2") that ended
// `how` without confirming `method`. An upload gets `upload`, the provider's own message for
// `how`. A deletion and any other change say to check `place` first, and a request that
// changes nothing says to try again.
QString unconfirmedMessage(Unconfirmed how, const QString& helper, const QString& method, bool mutation, Place place,
                           const QString& service, const QString& upload);
// `lanes`, when set, is polled every 100 ms while the helper works: how many extra
// requests it may run beside its own (upload slots lent to it, #1792). Each change goes
// to the helper as a {"lanes":n} control line.
QJsonObject exchange(const QString& program, const QString& method, QJsonObject params, qint64 perRequest,
                     const ExchangePolicy& policy, std::atomic_bool& stopping, Error& error, bool* uncertain,
                     std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                     DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill = {},
                     std::function<int()> lanes = {},
                     // `notice`, when set, hears a helper's {"event":"signIn",...} line (a
                     // Nextcloud Login Flow v2 page to open, #1872); without it such a line is malformed.
                     std::function<void(const QJsonObject&)> notice = {});
}
