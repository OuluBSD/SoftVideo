# SoftVideo

Video playback, recording, capture streaming pipelines, and raster animations for the U++ Ecosystem.

Part of the [OuluBSD](https://github.com/OuluBSD) project.

---

## Overview

`SoftVideo` provides modular video engine tools and controls decoupled from monolithic dependencies:

| Component | Package | Description |
|---|---|---|
| **Video Base** | `VideoBase` | Core-only building blocks: thread-safe frame retention ring with cursor readers, playback rate control (presets, pause, frame step), ffmpeg raw-video pipe (POSIX), moving test pattern |
| **Video Core** | `VideoCore` | Headless pixel buffers (`VsmImageBuffer`), frame source interfaces (`VsmFrameSource`), and streaming TCP client |
| **Video Player** | `VideoPlayer` | Live fullscreen/windowed video player, HUD diagnostic overlay (FPS/latency), and playlist viewer |
| **Video Capture** | `VideoCapture` | In-process V4L2 capture (USB cameras, HDMI capture cards): one reader thread, newest-frame reads for displays, sinks for recorders, driver timestamps (Linux) |
| **Fast JPEG** | `FastJpeg` | TurboJPEG decoding into `Image` with 1/2, 1/4, 1/8 DCT scaling for live video (falls back to `plugin/jpg` with `NOTURBOJPEG`) |
| **Video Server** | `VideoServer`, `VideoServerCore` | Live capture/video source server (camera, screen, image directory, test patterns, video files and network streams) over the VideoServer wire protocol, Y4M for players, or `--live`; the server itself is the `VideoServerCore` library, `VideoServer` is its command line |
| **Video Live** | `VideoLive` | Live broadcast of a frame ring as RTMP, HTTP-FLV, MJPEG and HLS with a status page, access tokens and a JSON control hook; ffmpeg encodes (POSIX) |
| **Video Recorder** | `VideoRecorder` | Records a VideoServer stream to MP4 through FFmpeg / libavcodec |
| **Raster Player** | `RasterPlayer` | Lightweight animated GIF and multi-page TIFF player control |

---

## Building & Verification

`SoftVideo` builds with [UppBuilder](https://github.com/OuluBSD/UppBuilder) across Linux, macOS, and Windows,
on top of [BazaarCore](https://github.com/OuluBSD/BazaarCore) checked out next to this repository:

```bash
uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoServer   # -> bin/VideoServer
uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoCheck && bin/VideoCheck
```

Headless checks (no camera or display needed; the ffmpeg parts are skipped when ffmpeg is missing):

| Check | Covers |
|---|---|
| `VideoCheck` | VideoBase and VideoCore |
| `VideoServerCheck` | VideoServerCore: sources, frame store, wire protocol, Y4M |
| `VideoLiveCheck` | VideoLive tokens and protocols; `--e2e` streams to ffmpeg/ffprobe players |
| `VideoCaptureCheck` | VideoCapture; `--device /dev/videoN` with hardware |

Per-package notes (build, verification, rules) are in `uppsrc/<Package>/AGENTS.md`.

---

## Continuous Integration

`SoftVideo` maintains an automated 4-platform CI matrix:
- **Ubuntu Linux Clang** (`CLANG`)
- **Ubuntu Linux GCC** (`GCC`)
- **macOS Apple Silicon Clang** (`CLANG_macOS`)
- **Windows MSVC** (`MSVS22x64`)

---

## License

MIT License (see [LICENSE](LICENSE)).
