# VideoCapture Agent Notes

Scope: `uppsrc/VideoCapture`.

## Purpose

In-process capture from V4L2 devices (USB cameras, HDMI capture cards) for
programs that show and record the same feed. One reader thread owns the device;
displays read the newest packet (`GetLatest` / `WaitLatest`), recorders add a
sink and get every packet. Nothing here decodes: packets are the device's
compressed frames (MJPEG), so a recorder can pass them to ffmpeg unchanged.

## Rules

- Headless: depends on `Core` only.
- Timestamps are monotonic microseconds from the driver (when it marks them
  monotonic) or from the monotonic clock; never computed from a frame count.
- Sinks run on the reader thread: copy or queue, never block.
- Linux only for now; other platforms compile and report "not supported".

## Verification

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests VideoCaptureCheck
    bin/VideoCaptureCheck                       # no hardware needed
    bin/VideoCaptureCheck --device /dev/video0 --frames 90

## Provenance

The V4L2 open / mmap / queue sequence follows `LinuxMJPEGCapture` in
`uppsrc/VideoServer/main.cpp` (commit 7b1f61c), rewritten with a reader thread,
poll-based dequeue, frame-rate negotiation, enumeration and sinks.
VideoServer does not use this package yet.
