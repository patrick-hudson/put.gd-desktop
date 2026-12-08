#pragma once
#include "Settings.h"
#include <QImage>
#include <QMimeData>
namespace putgd {
struct PayloadResult;
struct ClipboardPayload {
 QString kind;
 QStringList files;
 QByteArray bytes;
 QImage image;
 // kind "image" only: the verified PNG `image` was decoded from, pixel for pixel (the X11
 // capture helper's file). It is stored as it is instead of encoding the pixels again; any
 // change to `image` must clear it.
 QByteArray encodedPng;
 QString mime;
 // kind "files": a selected folder becomes one "<folder>.zip" artifact (#1105).
 bool zipFolders=false;
 static PayloadResult fromMime(const QMimeData&, const ResourceLimits&);
};
struct PayloadResult { ClipboardPayload payload; Error error; };
}
