# VideoServer Agent Notes

Scope: this file applies to `uppsrc/VideoServer`.

## Purpose

`VideoServer` is the command line front end of `VideoServerCore` and
`VideoLive`: it parses options, validates them, runs the one-shot modes
(`--self-test`, `--test-capture`, `--capture-after`, `-l`, `--ring-test`,
`--live-test`) and otherwise serves a source (camera, screen, image, image
directory, red or moving test pattern, video file, network stream, ffmpeg test
device) in one of three modes:

- the VideoServer wire protocol (default, `--port`, 8082);
- Y4M to a file, FIFO or stdout (`--y4m-out`) or to TCP clients (`--stream-y4m`;
  with `--max-frames` it serves one client and exits, otherwise clients one
  after another);
- live broadcast (`--live`): RTMP, HTTP-FLV, MJPEG, HLS, `/status` and the
  JSON control endpoint (`Live.cpp` over `VideoLive`).

Sources, the capture loop, the frame store, the protocol and Y4M live in
`uppsrc/VideoServerCore`.

## Build

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoServer
    uppbuilder.exe --bazaarcore ..\BazaarCore -a uppsrc -a tests -m MSVS22x64 VideoServer

Video files and streams are decoded in-process by libavcodec when `VideoCore`
is built with the `FFMPEG` flag (the `.FFMPEG` main config applies to this
package only, so by default it is not), otherwise by an `ffmpeg` child process
(POSIX). `--video-backend` picks one.

## Verification

- Without hardware:
  - `bin/VideoServer --help`
  - `bin/VideoServer --source red --self-test`
  - `bin/VideoServer --review-self-test`
  - `bin/VideoServerCheck` (library checks, see `uppsrc/VideoServerCore`)
  - `bin/VideoServer --source pattern --y4m-out - --max-frames 25 | mpv -`
  - `bin/VideoServer --live --rtmp-port 0 --source pattern`, then
    `curl localhost:8088/status` and `mpv http://localhost:8088/live/pattern.flv`
  - `bin/VideoLiveCheck --e2e` (live server end to end; needs ffmpeg)
- SkylarkManager `upptst/VideoFeedAppTests` with `VIDEOFEED_SERVER_BIN` set to
  this binary and `VIDEOFEED_PATTERN_SOURCE=pattern` exercises `--live` the
  way VideoFeedApp runs it (pattern, file, URL and camera channels).
- Capture-card and screen tests may fail when the device or display is
  unavailable; report those failures explicitly instead of masking them.

## Notes

- Keep option names, defaults and messages stable: scripts and other programs
  start this binary. SkylarkManager VideoFeedApp runs `--live --exit-with-parent
  --rtmp-port 0 --http-port P --bind IP` with `--source pattern`,
  `--device /dev/videoN --size 640x480 --fps 30`, `--video FILE` or `--url URL`,
  and the token secret in `VSM_LIVE_SECRET`; the live stream name must stay
  `pattern` by default (VideoFeedApp signs tokens for it).
- `--fps` paces the wire-protocol capture loop (see mgr issue 5: it is not
  honoured there yet). In `--live` and Y4M modes it is the camera's requested
  rate and the rate of sources without a native one; `--speed` then scales the
  pace of any source.
- Live mode closes inherited descriptors above stderr first and stops cleanly on
  SIGINT/SIGTERM (encoder stopped, temporary HLS directory removed).
- New behaviour belongs in `VideoServerCore`, not in `main.cpp`.

## History

SoftVideo's VideoServer and BrownBear's VideoServer were merged here
(December 2026): BrownBear contributed the live streaming (now `VideoLive`),
ffmpeg-decoded files, URLs and devices, Y4M output, speed control and the
JSON control endpoint; its raw-RGB wire protocol was dropped. BrownBear's own
test pattern stayed there (`RealtimeVideoFeed`, as a `VideoSource`).
Consumers: SkylarkManager VideoFeedApp (`--live`), BrownBear
`RealtimeVideoFeed` (wire protocol through VideoCore), VideoPlayer and
VideoRecorder here.
