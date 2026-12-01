#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QString>
namespace putgd::cli {
// Prints one JSON line on standard output.
void output(const QJsonObject&);
// An error response for this request ID, printed; returns 1.
int fail(const QString& requestId,const QString& code,const QString& message,const QJsonObject& details={});
// Sends one session request to the resident at `socket` (empty: the default socket),
// prints the resident's response and returns the exit code: 0 when ok.
int sendSessionRequest(const QString& socket,const QString& requestId,const QString& method,const QJsonObject& params);
// The passphrase in a --passphrase-file: the whole file is one line of at most 1 KB (normalized), with one
// optional line ending. An empty path is no passphrase. Anything else sets encrypt_passphrase_file.
QString readPassphraseFile(const QString& path,Error& error);
}
