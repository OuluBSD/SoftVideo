#include "VideoServerCore.h"
#include <plugin/jpg/jpg.h>

namespace Upp {

// v2 is negotiated only by a fresh, opt-in request. Legacy clients keep their
// exact 4-byte request / 8-byte response protocol.
const uint32 VIDEO_SERVER_V2_REQUEST_MAGIC = 0x32534d56; // "VMS2"
const uint32 VIDEO_SERVER_V2_REPLY_MAGIC   = 0x32534d56;
const uint32 VIDEO_SERVER_V2_VERSION       = 2;
const uint32 VIDEO_SERVER_V3_REQUEST_MAGIC = 0x33534d56; // "VMS3"
const uint32 VIDEO_SERVER_V3_REPLY_MAGIC   = 0x33534d56;
const uint32 VIDEO_SERVER_V3_VERSION       = 3;
const uint32 VIDEO_SERVER_V3_REVIEW_MAGIC  = 0x33524d56; // "VMR3"

String VideoServerYuvPacket(int w, int h, const unsigned char* data, int bytes)
{
	String pkt;
	pkt.Cat("YUV0", 4);
	uint32 ww = (uint32)w, hh = (uint32)h, sz = (uint32)bytes;
	pkt.Cat((const char*)&ww, 4);
	pkt.Cat((const char*)&hh, 4);
	pkt.Cat((const char*)&sz, 4);
	pkt.Cat((const char*)data, bytes);
	return pkt;
}

// This is deliberately rendered into the source JPEG, rather than into a
// dashboard-only copy.  It makes the image received by every consumer carry
// the exact source PTS that accompanies the frame in the v2/v3 protocol.
String FormatVideoTimecode(int64 timestamp_ms)
{
	if(timestamp_ms < 0)
		return "VIDEO --:--:--.---";
	int64 total_seconds = timestamp_ms / 1000;
	int milliseconds = (int)(timestamp_ms % 1000);
	int seconds = (int)(total_seconds % 60);
	int minutes = (int)((total_seconds / 60) % 60);
	int hours = (int)(total_seconds / 3600);
	return Format("VIDEO %02d:%02d:%02d.%03d", hours, minutes, seconds, milliseconds);
}

void DrawVideoTimecode(Image& image, int64 timestamp_ms)
{
	if(image.IsEmpty())
		return;
	String label = FormatVideoTimecode(timestamp_ms);
	Upp::Font font = SansSerif(28).Bold();
	Size text_size = GetTextSize(label, font);
	int padding_x = 12;
	int padding_y = 8;
	int x = 16;
	int y = max(8, image.GetHeight() - text_size.cy - 2 * padding_y - 16);
	SImageDraw draw(image.GetSize());
	draw.DrawImage(0, 0, image);
	draw.DrawRect(x, y, text_size.cx + 2 * padding_x, text_size.cy + 2 * padding_y, Black());
	draw.DrawText(x + padding_x, y + padding_y, label, font, White());
	image = draw;
}

bool ParseScreenRect(const String& text, Rect& out)
{
	Vector<String> p = Split(text, ',');
	if(p.GetCount() != 4)
		return false;
	int x = ScanInt(TrimBoth(p[0]));
	int y = ScanInt(TrimBoth(p[1]));
	int w = ScanInt(TrimBoth(p[2]));
	int h = ScanInt(TrimBoth(p[3]));
	if(w <= 0 || h <= 0)
		return false;
	out = RectC(x, y, w, h);
	return true;
}

static bool IsImageFileExt(const String& path)
{
	String e = ToLower(GetFileExt(path));
	return e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".bmp" || e == ".gif" || e == ".tif" || e == ".tiff";
}

bool CollectImageFiles(const String& dir, Vector<String>& files)
{
	files.Clear();
	FindFile ff(AppendFileName(dir, "*"));
	while(ff) {
		if(ff.IsFile()) {
			String p = AppendFileName(dir, ff.GetName());
			if(IsImageFileExt(p))
				files.Add(p);
		}
		ff.Next();
	}
	Sort(files);
	return !files.IsEmpty();
}

Image MakeRedImage(int w, int h, bool opaque)
{
	ImageBuffer ib(w, h);
	for(int y = 0; y < h; y++) {
		RGBA* row = ib[y];
		for(int x = 0; x < w; x++) {
			row[x].r = 255;
			row[x].g = 0;
			row[x].b = 0;
			row[x].a = 255;
		}
	}
	if(opaque)
		ib.SetKind(IMAGE_OPAQUE);
	return ib;
}

bool ReadVideoFrameAtOrAfter(VsmVideoFileFrameSource& decoder, int64 requested_pts_ms,
                             Image& image, String& error)
{
	error.Clear();
	if(requested_pts_ms < 0) { error = "requested video start PTS is negative"; return false; }
	int64 duration_ms = decoder.GetDurationMs();
	if(duration_ms >= 0 && requested_pts_ms >= duration_ms) {
		error = "requested video start PTS is outside source duration";
		return false;
	}
	for(;;) {
		if(!decoder.NextFrame(image, error)) return false;
		if(decoder.GetLastPtsMs() >= requested_pts_ms) return true;
	}
}

Image ImageFromRgb24(const byte* rgb, int w, int h)
{
	if(w <= 0 || h <= 0)
		return Image();
	ImageBuffer ib(w, h);
	RGBA* d = ~ib;
	for(int i = 0; i < w * h; i++, rgb += 3, d++) {
		d->r = rgb[0];
		d->g = rgb[1];
		d->b = rgb[2];
		d->a = 255;
	}
	return Image(ib);
}

void ImageToRgb24(const Image& img, Vector<byte>& rgb)
{
	int n = img.GetLength();
	rgb.SetCount(n * 3);
	const RGBA* s = ~img;
	byte* d = rgb.Begin();
	for(int i = 0; i < n; i++, s++, d += 3) {
		d[0] = s->r;
		d[1] = s->g;
		d[2] = s->b;
	}
}

bool VideoSourceFrameToImage(const VideoSourceFrame& frame, Image& out)
{
	if(!frame.image.IsEmpty()) {
		out = frame.image;
		return true;
	}
	if(frame.payload.GetCount() >= 2 && (byte)frame.payload[0] == 0xFF && (byte)frame.payload[1] == 0xD8) {
		out = JPGRaster().LoadString(frame.payload);
		return !out.IsEmpty();
	}
	return false;
}

}
