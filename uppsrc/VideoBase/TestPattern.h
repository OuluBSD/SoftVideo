#ifndef _VideoBase_TestPattern_h_
#define _VideoBase_TestPattern_h_

namespace Upp {

// Moving RGB24 test pattern: colour bars, a bouncing square, a 7-segment frame
// counter and a scrolling bar. Deterministic for (w, h, n, fps) and different
// for every frame number, so players visibly move and dropped frames show.
void RenderTestPatternFrame(int w, int h, uint32 n, int fps, Vector<byte>& rgb);

// Helpers for drawing into a packed RGB24 buffer (clipped to w x h).
void Rgb24FillRect(byte *rgb, int w, int h, int x, int y, int cx, int cy, byte r, byte g, byte b);
void Rgb24DrawDigit(byte *rgb, int w, int h, int x, int y, int size, int digit, byte r, byte g, byte b);

}

#endif
