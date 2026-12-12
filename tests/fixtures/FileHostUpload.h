#pragma once
#include "core/StorageProvider.h"
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QUuid>

namespace putgd::test {
// Both file hosts check the name and finish the upload synchronously.
inline UploadResult uploadPng(StorageProvider& host, const QTemporaryDir& directory,
                              const QString& name, const QByteArray& bytes, const Destination& target) {
    Artifact artifact;
    artifact.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QFile file(directory.filePath(artifact.id));
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.flush())
        qFatal("could not write the test upload");
    artifact.path = file.fileName();
    artifact.name = name;
    artifact.mime = "image/png";
    artifact.category = "images";
    artifact.bytes = bytes.size();
    artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    file.close();
    NameCheck check;
    host.checkName(target, artifact.name, [&](NameCheck result) { check = result; });
    if (check.status != "absent") return {"failed", {}, check.error};
    UploadRequest request{target, artifact, artifact.name, "publication-" + artifact.id, "absent", check.objectReference, check.concurrencyToken, {}};
    UploadResult out;
    host.upload(request, [&](UploadResult result) { out = result; });
    return out;
}
}
