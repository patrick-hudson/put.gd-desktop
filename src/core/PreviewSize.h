#pragma once
#include <QSize>
#include <atomic>
#include <QString>
#include <QUuid>

namespace putgd::preview {
// One resident owns the History database and its preview files. Tag
// measurements with the revision at their start, across worker threads.
inline std::atomic<quint64> storageRevision{0};
// Source eligibility can change without affecting storage totals.
inline std::atomic<quint64> sourceRevision{0};

// Accept only a complete History UUID as a cache filename.
inline bool validId(const QString& id){
 return id.size()==36&&!QUuid(id).isNull();
}
inline constexpr int lowEdge=256, highEdge=1280;
inline int taskEdge(const QString& task){
 return task=="previewHigh"?highEdge:task=="preview"?lowEdge:0;
}
inline constexpr qint64 maxBytes=8*1024*1024;

// Older thumbnails deliberately filled a 256 px box. High keeps small originals
// at their own size. Clamp the short side for very long scrolling captures.
inline QSize target(QSize source,int edge){
 if(edge==highEdge&&source.width()<=edge&&source.height()<=edge)return source;
 return source.scaled(edge,edge,Qt::KeepAspectRatio).expandedTo(QSize(1,1));
}
}
