# VideoLive Agent Notes

Scope: `uppsrc/VideoLive`.

## Purpose

`LiveStreamServer` broadcasts a `FrameRetentionRing` (VideoBase) of RGB24
frames to external players and browsers:

    ring --(cursor reader)--> ffmpeg (x264 + mjpeg) --> FLV hub  --> RTMP    rtmp://host:P/APP/STREAM
                                                                \--> HTTP-FLV http://host:P/APP/STREAM.flv
                                                  \--> MJPEG hub --> HTTP    http://host:P/APP/STREAM.mjpeg, .jpg
                                                  \--> HLS segments -------> http://host:P/APP/STREAM/index.m3u8

RTMP (play side), the HTTP server and the FLV/MJPEG fan-out are native; ffmpeg
is only the encoder. Every client has its own bounded queue: a slow client is
resynchronized on the next key frame and dropped when its socket stalls.

Also here: `/status` (JSON metrics, `LiveStreamStats`), `/APP/control?cmd=...`
(the `LiveControlFn` hook; VideoServer implements speed, preset, pause, resume,
step and info), and HMAC-SHA256 access tokens (`MakeLiveToken`,
`CheckLiveToken`; enabled by `LiveStreamConfig::token_secret`).

## Rules

- Depends on `Core` and `VideoBase` only.
- POSIX only (sockets, poll, fork, pipes). Elsewhere `Start()` fails with
  "supported on POSIX systems only"; tokens and `LiveStreamStats::ToJson` work
  everywhere.
- The default stream name is `pattern`: SkylarkManager VideoFeedApp signs its
  tokens for the name of VideoServer's pattern source and does not pass
  `--stream`.

## Verification

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests VideoLiveCheck
    bin/VideoLiveCheck          # AMF, RTMP chunks, FLV, hubs, tokens
    bin/VideoLiveCheck --e2e    # + ffmpeg encoder, ffprobe/curl/mpv/ffplay players (about a minute)

## Provenance

Moved from BrownBear `uppsrc/VideoServer/LiveStream.h/.cpp`, where it was
written (no ai-upp ancestor). BrownBear's own synthetic test pattern stayed
there; the tests use `RenderTestPatternFrame` instead.
