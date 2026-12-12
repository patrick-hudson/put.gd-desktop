#pragma once
#include <QSize>
#include <QString>

namespace putgd::preview {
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
