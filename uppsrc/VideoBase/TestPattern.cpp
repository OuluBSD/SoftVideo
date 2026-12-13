#include "VideoBase.h"

namespace Upp {

static const byte DIGIT_SEGS[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

void Rgb24FillRect(byte *rgb, int W, int H, int x, int y, int w, int h, byte r, byte g, byte b)
{
	for(int yy = max(y, 0); yy < min(y + h, H); yy++) {
		byte *p = rgb + ((size_t)yy * W + max(x, 0)) * 3;
		for(int xx = max(x, 0); xx < min(x + w, W); xx++, p += 3) { p[0] = r; p[1] = g; p[2] = b; }
	}
}

void Rgb24DrawDigit(byte *rgb, int W, int H, int x, int y, int s, int d, byte r, byte g, byte b)
{
	int m = DIGIT_SEGS[d % 10];
	int t = max(s / 5, 1);
	if(m & 1)  Rgb24FillRect(rgb, W, H, x + t, y, s - 2 * t, t, r, g, b);                 // a top
	if(m & 2)  Rgb24FillRect(rgb, W, H, x + s - t, y + t, t, s - t, r, g, b);             // b top right
	if(m & 4)  Rgb24FillRect(rgb, W, H, x + s - t, y + s, t, s - t, r, g, b);             // c bottom right
	if(m & 8)  Rgb24FillRect(rgb, W, H, x + t, y + 2 * s - t, s - 2 * t, t, r, g, b);     // d bottom
	if(m & 16) Rgb24FillRect(rgb, W, H, x, y + s, t, s - t, r, g, b);                     // e bottom left
	if(m & 32) Rgb24FillRect(rgb, W, H, x, y + t, t, s - t, r, g, b);                     // f top left
	if(m & 64) Rgb24FillRect(rgb, W, H, x + t, y + s - t / 2, s - 2 * t, t, r, g, b);     // g middle
}

void RenderTestPatternFrame(int W, int H, uint32 n, int fps, Vector<byte>& out)
{
	out.SetCount(W * H * 3);
	byte *rgb = out.Begin();
	fps = max(fps, 1);
	// colour bars: white, yellow, cyan, green, magenta, red, blue, black
	static const byte bars[8][3] = {
		{ 192, 192, 192 }, { 192, 192, 0 }, { 0, 192, 192 }, { 0, 192, 0 },
		{ 192, 0, 192 }, { 192, 0, 0 }, { 0, 0, 192 }, { 16, 16, 16 },
	};
	int bar_h = H * 2 / 3;
	for(int i = 0; i < 8; i++) {
		int x0 = W * i / 8, x1 = W * (i + 1) / 8;
		Rgb24FillRect(rgb, W, H, x0, 0, x1 - x0, bar_h, bars[i][0], bars[i][1], bars[i][2]);
	}
	// lower third: grey ramp
	for(int x = 0; x < W; x++) {
		byte v = (byte)(x * 255 / max(W - 1, 1));
		Rgb24FillRect(rgb, W, H, x, bar_h, 1, H - bar_h, v, v, v);
	}
	// bouncing square, one bounce cycle every four seconds
	int sq = max(H / 6, 4);
	int period = fps * 4;
	int phase = (int)(n % (uint32)period);
	int travel = max(W - sq, 1);
	int pos = phase < period / 2 ? phase * 2 * travel / period : (period - phase) * 2 * travel / period;
	Rgb24FillRect(rgb, W, H, pos, bar_h / 2 - sq / 2, sq, sq, 255, 255, 255);
	Rgb24FillRect(rgb, W, H, pos + sq / 4, bar_h / 2 - sq / 4, sq / 2, sq / 2, 0, 0, 0);
	// frame counter (7-segment) on a dark plate, top left
	int ds = max(H / 24, 6);
	String num = Format("%06d", (int)(n % 1000000));
	int plate_w = num.GetCount() * (ds + ds / 2 + 2) + 12;
	Rgb24FillRect(rgb, W, H, 2, 2, plate_w, 2 * ds + 12, 0, 0, 0);
	for(int i = 0; i < num.GetCount(); i++)
		Rgb24DrawDigit(rgb, W, H, 8 + i * (ds + ds / 2 + 2), 8, ds, num[i] - '0', 255, 235, 90);
	// scrolling bar at the bottom
	int bw = max(W / 8, 8);
	Rgb24FillRect(rgb, W, H, (int)(((int64)n * 6) % (W + bw)) - bw, H - 10, bw, 6, 255, 64, 64);
}

}
