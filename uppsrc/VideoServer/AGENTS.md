# VideoServer Agent Notes

Scope: this file applies to `uppsrc/VideoServer`.

## Purpose

`VideoServer` is the command line front end of `VideoServerCore`: it parses
options, validates them, runs the one-shot modes (`--self-test`,
`--test-capture`, `--capture-after`, `-l`) and otherwise serves a source
(camera, screen, image, image directory, red test pattern, video file) over
the VideoServer wire protocol. Sources, the capture loop, the frame store and
the protocol live in `uppsrc/VideoServerCore`.

## Build

    uppbuilder --bazaarcore ../BazaarCore -a uppsrc -a tests -m CLANG VideoServer
    uppbuilder.exe --bazaarcore ..\BazaarCore -a uppsrc -a tests -m MSVS22x64 VideoServer

The `.FFMPEG` main config enables in-process video decoding (`--source video`,
currently accepted on Windows only).

## Verification

- Without hardware:
  - `bin/VideoServer --help`
  - `bin/VideoServer --source red --self-test`
  - `bin/VideoServer --review-self-test`
  - `bin/VideoServerCheck` (library checks, see `uppsrc/VideoServerCore`)
- Capture-card and screen tests may fail when the device or display is
  unavailable; report those failures explicitly instead of masking them.

## Notes

- Keep option names, defaults and messages stable: scripts and other programs
  start this binary.
- New behaviour belongs in `VideoServerCore`, not in `main.cpp`.
