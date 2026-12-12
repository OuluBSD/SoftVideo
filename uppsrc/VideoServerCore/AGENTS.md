# VideoServerCore Agent Notes

Scope: `uppsrc/VideoServerCore`.

## Purpose

The frame server behind the `VideoServer` program, usable from other programs
and tests:

- `VideoSource` and its implementations: `RedVideoSource`, `ImageVideoSource`,
  `ImageDirVideoSource`, `ScreenVideoSource` (X11 / GDI), `CameraVideoSource`
  (Media Foundation on Windows, V4L2 MJPEG through `VideoCapture` on Linux),
  `FileVideoSource` (libavcodec through `VsmVideoFileFrameSource`).
- `VideoCapturePump`: the capture thread (grab, rescale to 1920x1080 unless
  no-touch, timecode for video, JPEG quality 100, publish, stats, pacing).
- `VideoFrameStore`: latest frame, review ring (v3), video pull permits, stats
  and the running flag shared by the pump and the server.
- `VideoFrameServer`: TCP accept loop and the wire protocol v1/v2/v3, described
  in `VideoServerCore.h`.

## Rules

- The wire protocol is shared with `VideoCore`'s `VsmVideoServerFrameSource`
  and other clients: keep existing requests and replies byte-compatible. New
  features are negotiated with a new magic, like v2 and v3.
- Platform code stays in `Platform.cpp`. Windows headers come before Core there.
- Sources report errors through `GetLastError()`; the pump prints them.

## Verification

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests VideoServerCheck
    bin/VideoServerCheck      # protocol, review ring, pump; no hardware needed
