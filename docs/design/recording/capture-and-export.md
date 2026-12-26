# Screen recording: capture and export engine

Part of [Screen recording](../recording.md).

## Capture and export engine (X11)

`putgd-record` resolves the target against the current RandR layout
(`X11Targets`): monitors by output name, the desktop as the root window, a
region as root coordinates inside the root, a window by decimal or `0x` XID
(captured through `ximagesrc xid=`, so it keeps its identity when moved).
Dimensions shrink to even values rather than growing into unselected pixels.

The live pipeline is `ximagesrc → queue (leaky) → colour converter (vapostproc
or videoconvert) → videorate → queue → H.264 encoder → h264parse → matroskamux`
with `pulsesrc device=@DEFAULT_MONITOR@ → AAC` when system audio is requested (#6, PR #981),
a second `pulsesrc` on the input device when the microphone is, and
`audiomixer` in front of the AAC encoder when both are
([Microphone](microphone-and-clicks.md#capture-and-mix), #1364). Click
highlights are drawn into the frames on the encoder's input
([Drawing](microphone-and-clicks.md#drawing)).
Capture, conversion and encoding run in their own threads: the capture queue
leaks its oldest frame rather than block the source when the stages behind it
fall behind, `videorate` restores the constant rate, and a frame the queue
had to leak is counted (`framesDropped` in `status()`, `frames:` in the debug
log). `videorate` also matters on X11 because ximagesrc skips frame numbers
when a grab runs late and the `va` encoders stamp their output contiguously
regardless: without it a 10 s recording on a three-monitor desktop played in
7.4 s. x264 runs frame threads with a short lookahead and a preset chosen by
pixel rate (veryfast up to about 1080p30, superfast to 1440p30 or 1080p60,
ultrafast above); zerolatency's two sliced threads stalled the capture at
1080p. The CPU stages take about two thirds of the cores, bounded, so the
desktop being recorded keeps its own. With [Unhinged mode](../text-recognition.md#unhinged-mode) on, `videoconvert`, `videoscale` (on GPU-converted PipeWire window streams), `x264enc` and `openh264enc` use every logical CPU, at least two threads. Encoders are tried in order `vah264lpenc, vah264enc,
vaapih264enc, x264enc, openh264enc` (AAC: `avenc_aac, fdkaacenc, voaacenc`)
by actually starting the pipeline, GPU first, and the chosen names are
reported in `recording.inspect` progress (`encoder` and `converter`). The VA encoders take NV12, the CPU
encoders I420. When `vah264lpenc` or `vah264enc` is tried and GStreamer's `va`
plugin provides `vapostproc`, the pipeline converts RGB (`BGRA`/`BGRx`) to `NV12`
on the GPU through `video/x-raw → vapostproc` directly into the VA encoder's
surface pool ([#3519](https://github.com/putgd/put.gd-desktop/issues/3519));
pinning system-memory `video/x-raw` ahead of `vapostproc` keeps throttled
PipeWire streams from negotiating `DMA_DRM` past frame stamping and colour
tagging, and an untagged RGB caps event arriving at `vapostproc`'s sink pad is
tagged `sRGB` (`tagRgbColorimetry`) and `vapostproc`'s output caps pin
limited-range BT.709 matrix with sRGB transfer and BT.709 primaries (`2:3:7:1`,
`gpuOutputColorimetry`) so Intel's `iHD` driver does not apply a BT.709 matrix
to `smpte170m`-tagged clips below 720p while Mesa avoids an sRGB-to-BT.709
gamma lift or primaries shift. On PipeWire window streams
with GPU conversion, `videoscale` (`add-borders=true`, `n-threads` matching the
CPU share) runs ahead of `vapostproc` so unresized frames pass through, resized
frames keep black borders, and `vapostproc` stays directly coupled to the VA
encoder's surface pool. When `vapostproc` is missing, refuses negotiation at
start, or fails before the first encoded frame (leaving microphone disconnects
and non-negotiation closed-window source errors on throttled streams to their
own recovery paths), the pipeline falls back to CPU `videoconvert` on the same
hardware encoder; if an ambiguous pre-first-frame error on an unthrottled
PipeWire stream tried throttled GPU conversion first and that also failed at
launch or before its first frame, the CPU fallback tries unthrottled again
before settling for throttled. `vaapih264enc`, `x264enc` and
`openh264enc` use CPU `videoconvert`. Bitrate for the bitrate-driven encoders is about 0.1 bit per
pixel per frame, bounded to 1.5–20 Mbit/s; the legacy `vaapih264enc` runs
at constant QP 24 because Intel's iHD driver refuses CBR and VBR for it
(that refusal, surfacing as "Internal data stream error", was why it used
to fail on Mint 22.3 and Ubuntu 26.04). Pause drops raw frames and samples on the
encoders' sink pads (never encoded buffers, which would leave P-frames with
missing references that strict decoders such as OpenH264 refuse). Pause and
Resume record one interval of pipeline running time that both branches share
(`src/record/PauseTimeline.cpp`): a frame or audio buffer captured inside it
is dropped (an audio buffer reaching into it is dropped whole), and everything
after it moves back by the paused time, the same for both tracks, so the
working clip's timeline excludes paused time and the audio-minus-video offset
after a resume is the one before it. The interval lasts a whole number of frames (the
nearest to the paused time), so frames after it stay on the frame grid that
the export's `fps` filter samples; off the grid they moved by up to half a
frame in the export while the audio didn't. Before #130 each branch measured its own
gap from its first buffer after the resume and continued one step after its
last kept buffer (a frame for video, a fixed 20 ms for 10 ms audio buffers),
which stepped the offset by −16 to +30 ms and left a 10 ms hole in the
audio. A recording stopped while paused keeps nothing after the pause. The
retained duration is measured from the first retained frame because some
encoders carry a constant timestamp offset.

**Encoder order (#89).** The order stays GPU first. The i915 hangs investigated
under #89 were in the compositor's context on the render engine, and the video
engine that `vah264lpenc` uses never reset. A software encoder first would cost
every Intel/AMD/NVIDIA user CPU time to work around one host's render-engine
fault. The encoder actually used stays in
`recording.capabilities` (`gstreamer.usableH264Encoders`, the first is used)
and in `recording.inspect` progress. If a GPU's encoder fails at
`prepare`, the probe moves on to the next one. The observations are in
[recording encoder records](../../history/recording-encoder-records.md);
kernel versions, drivers and the per-host table are in
[the closeout receipt](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-recording-closeout.md#89-gpu-first-encoder-order-kept).

Stop ends the clip at once: from that running time on nothing is kept, however
long the drain takes. It then sends EOS into each branch at the element after
its source, each from its own worker thread, and the clip is finished when the
muxer's EOS reaches the bus. Before #129 the EOS went through the pipeline to
the sources, and a source takes its streaming lock for it; `pulsesrc` holds
that lock while its thread waits, for audio or for room in the audio queue.
On a VM without a sound card the monitor of the suspended `auto_null` sink
sometimes stamps its buffers about 2³² ring-buffer segments (~497 days) in the
future: the muxer never takes them, the audio queue reads as full, the audio
thread blocks, and Stop blocked the helper's main thread until the resident gave
up with `recording_helper_timeout` (2 of 5 stops in the lab's Kubuntu 26.04
guest). The encoder probe now re-anchors audio stamped more than a second ahead
of the running time to its arrival and keeps that correction for the buffers
after it (`AudioClockGuard`; `PUTGD_RECORD_DEBUG_LOG` counts the corrections).
If a drain still doesn't finish within 10 s the capture stops anyway and keeps
what reached the file (its Matroska index is missing; the clusters decode);
`recording_stop_timeout` is left for a drain that wrote nothing. The helper stops on its own and reports `stopped` with reason
`budget` when the working clip nears its budget: `limits.maxFileBytes` minus a
reserve, and at most a third of the free disk above the system reserve (the
recording, its export and its upload copy each need room). `recording.prepare`
refuses with `disk_space_insufficient`, and the tray's Record action shows the
same message, when that third would be under 64 MiB, about a minute of a busy
1080p screen, instead of starting a recording that ends itself within seconds
(#213).
Progress events carry `durationUs`, `bytes`, `paused` and the encoder names.

When the helper stops a capture on its budget, the resident says why (#225). The
reason is `max_file_bytes` when the Largest file limit set the budget, and `disk_space`
when free disk set it or the disk has less than two minimum budgets left after the
capture. The review window shows a banner above the frame, the tray posts
**Recording stopped** with the same words, and `recording.inspect` returns
them as `stopDetails`, for example: "Recording stopped at 1:42 because it reached the
Largest file limit (2 MB, stopping at 1 MB to leave room to finish). Raise Largest file
in **Settings → Advanced → Resource limits** to record longer. The clip so far is ready for review."
A disk stop gives the free space and the reserve and asks to free up space before the
next recording. Either way the clip recorded so far stays in review, ready to trim,
save or upload. The resident logs `Recording stopped on its budget` with the figures.

Export runs in the helper with the FFmpeg libraries on the working clip. It keeps
the **kept spans** (the trim minus every cut, see
[Kept spans, cuts and frame gaps](#kept-spans-cuts-and-frame-gaps)) and lays them
end to end. Each kept frame reaches the filter graph already stamped with its output
tick, so one chain serves every format: RGB conversion, `fps` at the output rate (the
clip's own rate, at most 15 for animations; it holds each frame until the next
tick's and the last one until the output's end, so a gap becomes real repeated
frames), then per-cover `crop→avgblur→avgblur→overlay` (two box passes, as the preview
draws them; `boxblur` is GPL-only in FFmpeg) or `drawbox` enabled on
`gte(t,a)*lt(t,b)` over the ticks the cover applies to, and an optional `scale` to
`maxEdge`. Covers come after `fps` so that every output frame, a repeat inside a gap
included, is covered on its own.

Solid covers overwrite pixels before any blur samples them. When there are
drawings, the helper takes each scrubbed RGB frame from the filter graph, maps
its output tick to the span that owns it in `FrameGrid` and rounds the source
frame time once. This keeps the first tick after a cut in the new span. The
helper resolves Text and Step outlines on the GUI thread before handing the
edit to a worker. QPainter draws the active annotations in insertion order.
This happens before scaling, palette processing
or conversion to the encoder format. Both GIF passes use the same frames.
Drawing visibility uses the exact source time, without the extra safety margin
used for private covers. Preview workers use the same painter after covering
the picture. Only Redact is intended to hide private information.

The first encoder that opens comes from a preference list: MP4/H.264 tries
`h264_nvenc` (NVIDIA GPU, system-memory frames), then `h264_vaapi` (Intel
and AMD GPUs through libva), then `libx264` (`veryfast`, CRF 23) and
`libopenh264`; H.265 tries `hevc_nvenc`, `hevc_vaapi`, then `libx265`
(`faster`, CRF 26); WebM uses `libvpx-vp9` (`realtime` deadline, `cpu-used`
5, row threads); GIF is a two-pass `palettegen`/`paletteuse`; WebP is
`libwebp_anim`. NVENC is opened with `p4`/`hq`, VBR and a constant quality
target (26 for H.264, 28 for HEVC). VA-API iterates existing non-NVIDIA
`/dev/dri/renderD128`… render nodes in turn (skipping PCI vendor `0x10de` or
`DRIVER=nvidia` in sysfs and skipping VA-API altogether when
`LIBVA_DRIVER_NAME=nvidia`, without passing a default `nullptr` node, so
`nvidia-vaapi-driver` is never loaded via libva while native NVENC and
CUDA/NVDEC handle NVIDIA GPUs; #2520), allocates an NV12 surface pool, uploads
each filtered frame with `av_hwframe_transfer_data` and encodes with constant
QP (24 for H.264, 26 for HEVC), the one rate control every VA driver offers;
AMD's `radeonsi` and Intel's `iHD` share this path, with no B-frames. An
encoder that does not open (no driver, no entry point, as HEVC on a UHD 630)
is skipped for the next candidate, so other machines keep the CPU path. HEVC
in MP4 is tagged `hvc1` for Apple players. VA-API encoders are opened without
`AV_CODEC_FLAG_GLOBAL_HEADER`, so the MP4 muxer builds `hvcC`/`avcC` from the
first packet's in-band parameter sets. `radeonsi` rewrites those sets to what it
actually coded (HEVC transform depth and 1088-row coding height, H.264
`transform_8x8_mode_flag`), while libavcodec's extradata keeps its own values.
From FFmpeg 8.0 the muxer drops in-band sets from `hvc1` tracks, so with a global
header AMD HEVC exports decoded as garbage. Every FFmpeg from 6.1 on builds a
valid sample entry this way (#1249). The working clip is decoded with frame and
slice threads on every core. Audio is rebased on the clip's timeline with `asetpts` to the
clip's first video frame (so sample 0 is that frame; a gap before the first sample
becomes silence, see "Timestamps and A/V sync"), then turned from the clip's timestamps
into contiguous samples by `aresample` (`async=1`, 1 ms hard compensation), so a hole in
the clip's audio (such as a pause leaves) becomes silence and an overlap is cut instead of
later audio moving earlier (#130). There is no `atrim`: the kept ranges are cut from that
sample timeline in `KeptAudio` and joined, with only the edit's own kept time heard and
the extra output time the video's frame grid needs at a span's edges silent (the seam rules
are under
[Kept spans, cuts and frame gaps](#kept-spans-cuts-and-frame-gaps)). Each side of a join
fades over 4 ms so a join never clicks. It is encoded as AAC (MP4) or Opus (WebM). MP4 output is written with `faststart`.

Opus packets are 20 ms. The last one carries the end trim as Matroska
`DiscardPadding`, which `ffprobe` shows as `Skip Samples` side data, and
every packet decodes. FFmpeg 8.0.x (Kubuntu 26.04 ships 8.0.1) logs
`[opus] Error parsing Opus packet header.` once at the end of every Matroska
or WebM Opus stream. That includes files written by the `ffmpeg` CLI and
ones without padding. The message comes from the demuxer's Opus parser, which
checks the empty flush buffer at EOF, and the decoded audio is unchanged. It
came in with FFmpeg commit 37155d68ec and was fixed in 8.1 by 618fc15e65,
not backported to 8.0. FFmpeg 7.1 (Debian 13) and 8.1 (Fedora 44) print
nothing (#119). `export_av_sync_contract` decodes every audio packet of WebM
exports with the native and libopus decoders.

`libx265` can stay below real time at `faster`, which is why the GPU paths come
first ([measured speeds](../../history/recording-encoder-records.md#export-speeds-on-the-workstation-2026-10-18)). H.265 links do not play in Firefox or Chrome on Linux; both format
menus say so in the item tooltip and the review status, and the default
stays H.264. Each decode pass
opens its own demuxer and verifies that a backward seek did not overshoot its target
(Matroska clips whose first cluster has no cue point otherwise start at the next
keyframe). Preview decodes the frame at or after the
requested time and applies the masks active at that source time with a box
blur or a solid fill. The preview and the export are separate renderers: the preview checks
the requested instant and the shown picture's captured instant, and the export also
checks display-interval overlap (see "Covers" under
[Kept spans, cuts and frame gaps](#kept-spans-cuts-and-frame-gaps)), so they can differ at
a frame gap or after a cut.

### Kept spans, cuts and frame gaps

The edit's `cuts` are stretches of source time left out of the output; the **kept
spans** are `[trimStart, trimEnd)` minus every cut. `recording::KeptSpans` is the one
map between source time and output time for the review's clocks, the previews and the
GIF and WebP limits; export builds a second map from it on the clip's frame grid
(below). Three durations come out of that, and the docs name which one a field uses:

| Duration | What it is | Where it appears |
| --- | --- | --- |
| **Source length** | the working clip's length | `durationUs` in the session |
| **Kept time** | the length of the edit's own kept spans | the review's output clock and length, `outputDurationUs`, `retainedUs` in the session, and the GIF and WebP length limit (checked by the resident) |
| **Export grid time** | the kept time laid on the output frame grid: whole ticks of 1/`fps`. For an edit on the grid it is the review clock's length rounded to a tick; an animation is capped at whole frames of kept time (see below) | what the exporter encodes, and the length `progress.exportFraction` runs over |
| **Exported duration** | the end of the last output tick: the last encoded frame's timestamp plus one tick. It can differ from the review clock (the clock is not a whole number of ticks, an animation is capped, or the export has one tick for a very short kept time) | `lastExport.durationUs`, set for a completed local copy (a finished upload ends the session, which no longer answers; follow it with `operation.inspect`) |

`recording.preview`'s `outputTimeUs` is a **position** in the output, not a duration. The
first replies to `recording.upload` and `recording.saveCopy` are the session as `inspect`
shows it: `state: exporting`, with `retainedUs` (kept time) and the source `durationUs`;
no exported duration exists yet.

**On the clip's frame grid.** A demux-only pass reads the frame times from the
packets; nothing is decoded for it. For each kept span `[S, E)` it looks for the first
frame at or after S and the first frame at or after E, and applies the rules below
(1/15 s, the adaptive rate's floor interval `AdaptiveRate::floorFps`, is 66,666 µs).
Frame times are compared with the edit's edges with a **timestamp tolerance**. The
review's edges sit on the grid edge *k*, round(*k* × 10⁶ / `fps`) µs, while a Matroska
container stores whole milliseconds, so a stored frame can lie up to half a container
tick before the edge it truly belongs to (frame 154 of a 30 fps clip is stored at
5133 ms for 5.133333 s). The tolerance is half the video container tick, 0.5 ms for
Matroska, when that tick is a millisecond or finer; a coarser time base has none and the
bounds are strict. Inside it a frame counts as on the edge, so a frame-exact edge from the
review never lets the first cut frame, or the frame past the trim end, through. An edge
that lies between two frames (only the agent API can make one, and it snaps to the grid
first, see [the edit model](session-contract.md#time-geometry-and-the-edit-model)) may drop
a kept frame whose time rounds away, at most one per span end. The snapped spans are then
laid on the output grid of ticks of 1/`fps` seconds. Span *i* ends on output tick
round(*K_i* × `fps`), where *K_i* is the **snapped source end mapped
through the original kept spans** (the edit's own map, so the review clock's value for
that end), and the last span ends on the clock total. Bounds are then clamped so that every
span with at least one output frame of kept time keeps a tick while the total has enough;
a span shorter than a frame may get **zero** ticks, its time going to its neighbours. Each
frame in a span lands on the tick nearest its time from the span's start, and the last
picture of a span that rounds past the span's last tick takes that tick when the picture
there would only be a repeat (it would otherwise never be shown). At the clip's own rate a
join is one ordinary frame step, and millisecond-rounded Matroska timestamps at 60 fps
cannot put two kept frames on one tick. A join does not always keep each adjacent picture:
the **output frame rate** resamples, and a GIF or WebP runs at no more than 15 fps, so
neighbouring pictures can merge (a downscale does not drop or merge pictures). Frame
selection, output ticks, cover intervals, the audio layout and progress all use this
snapped map. An export that keeps no frame is refused. An animation (GIF or WebP) is capped
at whole frames of kept time, but the export always has **one tick for the whole export**
(not one per span), so an animation of less than one frame's worth of kept time lasts one
frame, which is longer than the kept time. A GIF also stores times in centiseconds, which
can extend an animation: one 15 fps tick of 66.667 ms can be stored as 70 ms.

**When frames are far apart.** The frame grid has gaps, for two reasons. After the
adaptive rate steps down, the encoder never sees `videorate`'s repeats
([#1045](https://github.com/putgd/put.gd-desktop/issues/1045)), and a static
PipeWire or wlr screen resends its picture only once per 1 s keepalive, so a still
screen leaves gaps of about a second. Snapping a span to the nearest frame would then
move its edge by up to a second, and drop the narration over the still picture. So the
rules at a span's start S and end E are:

- **Start S.** The first frame at or after S, if it comes within 1/15 s of S, starts
  the span: the span snaps to that frame. If that frame is later than 1/15 s, and a
  frame exists before S, the span starts at S exactly and opens on the frame on screen
  at S: the last frame before S, which may lie in a cut or before the trim. That is
  the right picture for that moment, and the cover rule below applies to it as to any
  frame. If no frame exists before S, the span snaps forward to the first frame.
  **Trailing gap.** If no frame exists at or after S at all, that span and every
  later span are dropped: nothing after the last frame is kept.
- **End E** (the trim end, or a cut's start). The first frame at or after E, if it
  exists and comes within 1/15 s of E, ends the span at that frame's time, so the last
  kept frame lasts as long as it did. If no such frame exists, or it comes later than
  1/15 s, the span ends at E exactly: the last kept frame stays on screen until E.
- **Audio** is placed by the snapped map but gated by the edit's own kept ranges, in two
  steps. *Placement* follows the snap: audio pieces start at the snapped source start and
  fill their allocated ticks (the extra output time that snapping adds being silence), laid
  end to end at their tick positions. *Audibility* follows the original kept ranges: only
  audio inside the edit's own kept time is heard, so leading kept audio before a
  snapped-forward start can be omitted, and audio from inside a cut, before the trim or
  after its end is gated out. A kept range `[a, b)` is half-open on samples: it holds the
  first sample at or after `a` up to, not including, the first sample at or after `b`.
  Because a stored audio time can be half the audio container's tick off (24 samples at
  48 kHz for Matroska's millisecond), each kept range is heard from that many samples
  inside both its edges. A gap in the clip's own audio (such as a pause leaves) stays
  silent without moving the audio after it across a cut. **Known limit:** when the source
  audio has a millisecond timestamp gap, up to about 1 ms of audio near a cut edge can
  remain. The 4 ms fade at the seam attenuates it; there is no guarantee that it is silent.

**Seeking over cuts.** A decode pass reads on through a cut when the next span's
keyframe lies before it (nothing is wasted), and seeks past the cut when the keyframe
lies inside it. A span that opens on a held frame starts decoding from that frame.

**Covers.** A cover is in source time, and one rule applies everywhere: **a frame is
covered if its display interval overlaps the cover mapped through the kept spans
(abutting parts joined, so a cover over a cut is one interval), or if the picture it shows
was captured under the cover.** (A source frame also counts as covered when its own
display interval, from its stored time to the next frame's, overlaps the cover's source
span at all, so a cover never misses a frame because of where inside a frame it starts or
ends. Covers only ever grow: there is no cap of one frame on that growth.) A picture covered
**only** because its display overlaps the cover (it was not captured under it) is covered for
as long as it is shown, up to the next shown picture's tick; where the export puts a span's
last picture on the span's last tick (because the next picture rounds past the span), that
last tick is not covered by this display rule. Covers by capture time and by output time are
unchanged. Both parts hold for held and repeated frames. So a cover
wholly inside a frame gap covers the picture held over it; a frame held across a cut
from footage a cover covers stays covered; a frame captured while a cover was active and
shown after its end is covered there too; and **a cover wholly inside a cut, or outside
the trim, still covers a picture that is held into a kept span**: the picture on screen at
that kept time may come from inside the cut. Container timestamp rounding does not
matter: a GIF counts centiseconds and shows a frame at 70 ms instead of 66.7 ms, and a
frame is covered when **either** its ideal display interval **or** its centisecond-rounded one
overlaps the cover; a capture time within the timestamp tolerance of the cover's bound
counts as inside (uncertainty is covered). **Known limit, at cut seams only:** within a kept
span the exporter checks both the ideal and the centisecond-rounded display intervals, but
across a cut seam on a 66.667 ms tick the previous GIF picture can stay visible until 70 ms,
uncovered by a cover that starts in the next span. That picture was captured before the
cover, in the earlier span, so it shows nothing covered. To gather the frame times under each cover the exporter reads
each cover's kept parts once more, demux only.

**Previews.** `previewFrame` and the review's exact skim frame check the cover against
**two instants**: the requested time and the captured time of the picture they show. The
export also checks display-interval overlap, so the preview can show a later picture
where the export holds an earlier one, and a held picture in the export can come from
inside a cut (the picture on screen at that kept time). During playback, each kept
span has its own sequence of pictures. If a drawing or cover starts or ends while a
picture is held, the worker renders that picture again at the boundary. A cover
applies if it is active at the stored picture time or at the time being shown.
Drawings follow the time being shown. Check the export before sharing sensitive footage.

**GIF palette.** A GIF is two passes over the same kept frames. Pass one builds the
palette from exactly the frames pass two encodes (only kept frames), with
`palettegen` in `diff` mode, which counts the first frame in full and then only the
colour a pixel changes *from*. A colour that appears and stays to the end (a cover
that reaches the trim end, a last slide) would never be counted and would come out in
the nearest earlier colour, so after the last frame one more goes in with every byte
inverted. Every pixel changes, so the last frame is counted in full, and the inverted
frame, followed by nothing, counts nothing. The palette builder takes each frame as it
arrives, so the pass holds one frame at a time (a 60 s 720p GIF peaks near 175 MB, not
2.7 GB).

### Selectors

Selectors (the X11 native overlay, the Qt fallback, the KDE Wayland layer
surfaces and the recorder's own) repaint only the outline strips and the pills
of the previous and the next state, and the native overlay presents at most
once per display refresh (#6). `PUTGD_REGION_DEBUG_LOG=<file>` appends one
line per selection with the pointer moves, paints or presents and their
timing. The test harness scripts [fluidity.py](https://github.com/putgd/test-harness/blob/trunk/tools/lab/fluidity.py)
and [fluidity_run.py](https://github.com/putgd/test-harness/blob/trunk/tools/lab/fluidity_run.py) measured a
recording's distinct frames per second and a drag's cost per build on a
physical desktop ([receipt](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-31-fluidity-campaign.md)).

### Lab diagnostics

`PUTGD_RECORD_DEBUG_LOG=<file>` appends pipeline and command
traces (an export adds a line per export grid and per decode pass),
`PUTGD_RECORD_KEEP_WORKING=<dir>` keeps a copy of each working clip,
`putgd-record --export CLIP OUT.ext [--codec h264|h265|vp9] [--max-edge N]
[--trim startUs endUs] [--cut startUs endUs]... [--no-audio]` exports a kept clip the
way the review does and prints the encoder, frame count, bytes and wall time; `--cut`
takes source microseconds and repeats, one per cut, so a lab run can export a cut or a
frame-gap case without a review window; the times go to the exporter as given, without the
resident's snap to the frame grid. `putgd-record --filmstrip CLIP N [TILE_WIDTH]` runs the
production thumbnail worker (`Filmstrip`) in a standalone diagnostic, not through the
review window: it asks for N tiles (1–48, tile width 8–1024, default 128) spread across the
clip, the two ends first, and prints one JSON line: `tiles`, `tile` (the tile size,
`"WxH"`), `first_two_ms` and `all_ms` from opening the clip, `decoded`, `cached`,
`peak_rss_kib`, the clip's `duration_ms` and `canvas`. It is how the thumbnail timings in
[Thumbnails and skimming](overlay-and-review.md#thumbnails-and-skimming) are rechecked on a
build.
`PUTGD_RECORD_EXPORT_ENCODERS=<comma list>` replaces the encoder preference
order for such timing runs; `PUTGD_RECORD_GPU_CONVERT=off` disables GPU
`vapostproc` colour conversion and forces CPU `videoconvert` on the same encoder
for A/B comparisons ([#3519](https://github.com/putgd/put.gd-desktop/issues/3519));
`putgd-record --preview CLIP US OUT_PNG` renders a single
preview frame at `US` microseconds (max edge 1280 px) to `OUT_PNG`; `putgd-record --motion CLIP [SAMPLES]` prints the
mean frame difference between frames sampled across a clip (about 0.01 for a
still picture), so a recording test can require that it captured movement.
`putgd-record --click-check CLIP FROM_MS,TO_MS,X,Y...` checks pixel changes near each
`(X, Y)` coordinate across `[FROM_MS, TO_MS]` against the first frame of that span and
prints one JSON object (for pointer-arrival and click-ring verification).
`putgd-record --microphones [DEVICE]` prints the inputs a recording can narrate
from, as `recording.microphones` returns them.
In test builds (`PUTGD_TESTING_HOOKS`, `BUILD_TESTING=ON` with an empty `PUTGD_RELEASE_TAG`),
`PUTGD_RECORD_REVIEW_DELAY_MS` delays review preview frame requests (used by the UI catalog
to hold a loading state); release builds compile it out.
For system audio and the microphone, `putgd-record --av-marker OUT.mkv SECONDS [--moving]` writes a
synthetic marker clip (MJPEG and PCM in Matroska, built-in FFmpeg encoders
only): black 1280×720 frames with a white flash and a 1 kHz tone burst, both
100 ms, at the start of every second. Play it in the recorded area with
system audio on, then `putgd-record --av-sync CLIP` decodes the recording in
one demux pass, finds the flash onsets (mean luma rising edges) and burst
onsets (2 ms RMS envelope), pairs each flash with the nearest burst within
half a period and prints JSON with every offset (`offsetsMs`, audio minus
video, positive when the sound is late), `medianMs` and `spreadMs`; the
marker itself measures 0 ms. `--moving` adds a white bar that sweeps across
the picture, so a recording of the marker also scores motion; the offsets are
the same. `--av-sync CLIP --tone HZ` (repeatable) adds `tones {"<hz>":
{medianAmplitude, maxAmplitude, activeFraction, blocks}}`, the level of that
tone in 50 ms blocks of the mono mix across the whole track (a full-scale sine
in both channels reads 1.41), and then a clip without flashes, bursts or an
audio stream still answers, with `error` naming what was missing: that is how a
run shows that a tone is absent as well as present. The resident never runs these diagnostic modes
or reads what they write.

The AppImage's own helper runs all of these on its working clips and on saved
MP4 (H.264), WebM and GIF copies: its FFmpeg adds the `mov` and `gif`
demuxers, the Opus, GIF, MJPEG and PCM decoders and libvpx's VP9 decoder
(libvpx is already bundled for VP9 export), and the MJPEG and PCM encoders for
`--av-marker`. Extract the image and run it headless with `APPDIR` set, for
example `./putgd-*.AppImage --appimage-extract`, then
`APPDIR=$PWD/squashfs-root squashfs-root/usr/bin/putgd-record --motion COPY.mp4 8`.
It can't read H.265 MP4 copies (FFmpeg's HEVC decoder would add 0.34 MiB to
the image) or WebP ones (the image's FFmpeg builds no animated WebP demuxer or
decoder): score H.265 copies with a distro build of `putgd-record`, and WebP
copies with Pillow. Each CI
AppImage build runs `tools/releases/appimage_diagnostics.py` on the extracted
image: the helper writes a marker clip, exports it to MP4, WebM and GIF, and
`--motion`, `--preview` and, for the clips with sound, `--av-sync` must read
every copy.
