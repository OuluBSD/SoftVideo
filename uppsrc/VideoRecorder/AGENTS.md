# VideoRecorder Agent Notes

Scope: this file applies to `uppsrc/VideoRecorder`.

## Purpose

Record a running `VideoServer` stream (wire protocol, through VideoCore's
`VsmVideoServerFrameSource`) into reusable regression video files and sidecar
manifests.

## Build

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoRecorder
    uppbuilder.exe --bazaarcore ..\BazaarCore -a uppsrc -a tests -m MSVS22x64 VideoRecorder

Needs the libavformat/libavcodec/libavutil/libswscale development files
(Windows: the FFmpeg DLLs, delay-loaded; `--ffmpeg-dll-dir`).

## Verification

    bin/VideoServer --source pattern --port 8090 & sleep 3   # server startup
    bin/VideoRecorder --port 8090 --seconds 3 --out /tmp/rec.mp4
    ffprobe -v error -show_entries stream=codec_name,width,height /tmp/rec.mp4

## Notes

- The recorder writes MP4 directly through FFmpeg/libavcodec/libavformat.
- Do not reintroduce the old `JPEG frame sequence -> ffmpeg.exe -> mp4`
  default path. Per-frame image dumps are allowed only behind explicit
  diagnostics flags.
- Keep stdout diagnostics explicit; long captures must show progress.
- Source files include `VideoRecorder.h` first.
