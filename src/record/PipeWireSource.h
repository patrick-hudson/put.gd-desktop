#pragma once
#include <QString>

namespace putgd::record {
// Registers a private subclass of GStreamer's `pipewiresrc` ("putgdpipewiresrc")
// whose GstBaseSrc::get_times returns GST_CLOCK_TIME_NONE on every buffer.
//
// As a live GstBaseSrc whose buffers carry the compositor's CLOCK_MONOTONIC
// header PTS, plain `pipewiresrc` adds one constant to every timestamp so that
// the first frame equals its arrival time, then waits on the pipeline clock
// whenever a later frame arrives ahead of that offset. When the first frame
// carries a startup readback delay (#86) or an idle output's stale presentation
// timestamp (KWin 6.3.6's lastPresentationTimestamp, #3655), every fresh frame
// blocks for that delay while PipeWire's small buffer pool fills.
//
// Returns "putgdpipewiresrc", or an empty string if `pipewiresrc` is unavailable.
QString noSyncPipeWireSource();
}
