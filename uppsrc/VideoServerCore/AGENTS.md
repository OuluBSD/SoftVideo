# VideoServerCore Agent Notes

Scope: `uppsrc/VideoServerCore`.

## Purpose

The frame server behind the `VideoServer` program, usable from other programs
and tests:

- `VideoSource` and its implementations: `RedVideoSource`, `PatternVideoSource`
  (moving test pattern from `VideoBase`), `ImageVideoSource`,
  `ImageDirVideoSource`, `ScreenVideoSource` (X11 / GDI), `CameraVideoSource`
  (Media Foundation on Windows, V4L2 MJPEG through `VideoCapture` on Linux;
  device path, size and rate in `CameraVideoConfig`), `FileVideoSource`
  (libavcodec through `VsmVideoFileFrameSource` when built in, otherwise an
  ffmpeg child process through `VideoFfmpegPipe`, which also reads URLs,
  `lavfi:` test sources and V4L2 devices).
- `VideoCapturePump`: the capture thread (grab, rescale to 1920x1080 unless
  no-touch, timecode for video, JPEG quality 100, publish, stats, pacing).
- `VideoFrameStore`: latest frame, review ring (v3), video pull permits, stats
  and the running flag shared by the pump and the server.
- `VideoFrameServer`: TCP accept loop and the wire protocol v1/v2/v3, described
  in `VideoServerCore.h`.
- `WriteVideoY4m`, `RunVideoY4mServer`: YUV4MPEG2 4:4:4 for players, paced and
  optionally speed/pause/step controlled by a `PlaybackRateControl`.
- `ImageFromRgb24`, `ImageToRgb24`, `VideoSourceFrameToImage`: the decoded
  frames the live and Y4M outputs need.

## Rules

- The wire protocol is shared with `VideoCore`'s `VsmVideoServerFrameSource`
  and other clients: keep existing requests and replies byte-compatible. New
  features are negotiated with a new magic, like v2 and v3.
- Platform code stays in `Platform.cpp`. Windows headers come before Core there.
- Sources report errors through `GetLastError()`; the pump prints them.
- BrownBear's raw-RGB wire format (and its frame-size request) is not supported:
  clients use the v1/v2/v3 protocol through `VsmVideoServerFrameSource`.

## Verification

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests VideoServerCheck
    bin/VideoServerCheck      # protocol, review ring, pump, pattern, Y4M; no hardware needed
                              # with ffmpeg in PATH also the ffmpeg file backend
