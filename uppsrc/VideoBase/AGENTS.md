# VideoBase Agent Notes

Scope: `uppsrc/VideoBase`.

## Purpose

Building blocks shared by video servers, players and feeds:

- `VsmFrame` and `FrameRetentionRing` (`VsmFrameRing`): fixed-capacity,
  thread-safe ring of raw frames. Every frame gets a sequence number; cursor
  readers (`ReadNext`, `WaitNext`, `ReadLatest`) follow it at their own pace;
  drops are counted per policy (`DROP_OLDEST`, `DROP_NEWEST`).
- `PlaybackRateControl`: speed factor and presets (0.25x to 4x), pause and
  frame stepping.
- `VideoFfmpegPipe`: decodes files, V4L2 devices and lavfi test sources
  through an ffmpeg child process into raw RGB24 or RGBA frames.
- `RenderTestPatternFrame`: a moving RGB24 test pattern (colour bars, a
  bouncing square, a frame counter) for servers and tests.

## Rules

- Depends on `Core` only, so it builds on any U++ Core (BazaarCore or
  upstream). Anything that needs `Draw` or BazaarCore extensions goes in
  `VideoCore`.
- `VideoFfmpegPipe` is POSIX only (popen and a shell). Elsewhere it compiles,
  `HasFfmpeg()` is false and `Open()` reports "not supported".

## Verification

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests VideoCheck
    bin/VideoCheck      # checks 4-6; the ffmpeg check is skipped without ffmpeg

## Provenance

Moved from BrownBear `uppsrc/VideoServer` (FrameRing.h/.cpp and two classes of
VideoServer.h/.cpp) at commit e40b7bf, where they were written.
`TestPattern.cpp` reuses BrownBear's 7-segment digit helpers (`LiveStream.cpp`);
the pattern itself is new.
