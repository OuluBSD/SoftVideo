# VideoPlayer Agent Notes

Scope: this file applies to `uppsrc/VideoPlayer`: live VideoServer viewer window.

## Package Map

- `VideoPlayer.h`: package main header.
- `main.cpp`: `VideoPlayerWindow` and the entry point.

## Build and Run

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoPlayer
    uppbuilder.exe --bazaarcore ..\BazaarCore -a uppsrc -a tests -m MSVS22x64 VideoPlayer
    bin/VideoPlayer --host 127.0.0.1 --port 8082

Try it without hardware against `bin/VideoServer --source pattern`.

## Implementation Notes

- Connecting and polling use `VsmVideoServerFrameSource` from `VideoCore`
  (wire protocol v1/v2, see `uppsrc/VideoServerCore`).
- A background thread polls frames continuously using `ReadFrame()` (with a bounded timeout).
- Decoded frames are converted from `VsmImageBuffer` to U++ `Image` in the background thread.
- Thread-safe updates to the GUI thread are posted using `PostCallback`.
- Aspect-ratio preserving scaling is done natively in `Paint` using `Draw::DrawImage`.
- A minimalist HUD overlays the bottom of the window, offering reconnection options and diagnostic info (FPS, Latency).
- Keyboard shortcuts: `Escape` or `q`/`Q` closes the window.
- Mouse interaction: Left click and drag to move the frameless window. Right click to show a context menu.
