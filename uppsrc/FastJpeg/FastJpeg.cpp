#include "FastJpeg.h"

#ifdef flagNOTURBOJPEG
#include <plugin/jpg/jpg.h>
#else
#include <turbojpeg.h>
#endif

namespace Upp {

int FastJpegDecoder::ScaleFor(Size source, Size target)
{
	if(source.cx <= 0 || source.cy <= 0 || target.cx <= 0 || target.cy <= 0)
		return 1;
	for(int d = 8; d > 1; d /= 2)
		if((source.cx + d - 1) / d >= target.cx && (source.cy + d - 1) / d >= target.cy)
			return d;
	return 1;
}

#ifndef flagNOTURBOJPEG

FastJpegDecoder::FastJpegDecoder()
{
	handle_ = tj3Init(TJINIT_DECOMPRESS);
}

FastJpegDecoder::~FastJpegDecoder()
{
	if(handle_)
		tj3Destroy((tjhandle)handle_);
}

Size FastJpegDecoder::GetSize(const String& jpeg)
{
	tjhandle h = (tjhandle)handle_;
	if(!h || tj3DecompressHeader(h, (const unsigned char*)~jpeg, jpeg.GetCount()) < 0) {
		last_error_ = h ? String(tj3GetErrorStr(h)) : String("tj3Init failed");
		return Null;
	}
	return Size(tj3Get(h, TJPARAM_JPEGWIDTH), tj3Get(h, TJPARAM_JPEGHEIGHT));
}

bool FastJpegDecoder::Decode(const String& jpeg, Image& out, int scale_denom)
{
	tjhandle h = (tjhandle)handle_;
	if(!h) {
		last_error_ = "tj3Init failed";
		return false;
	}
	if(tj3DecompressHeader(h, (const unsigned char*)~jpeg, jpeg.GetCount()) < 0) {
		last_error_ = tj3GetErrorStr(h);
		return false;
	}
	int w = tj3Get(h, TJPARAM_JPEGWIDTH);
	int hh = tj3Get(h, TJPARAM_JPEGHEIGHT);
	if(scale_denom != 1 && scale_denom != 2 && scale_denom != 4 && scale_denom != 8)
		scale_denom = 1;
	tjscalingfactor sf = { 1, scale_denom };
	if(tj3SetScalingFactor(h, sf) < 0) {
		last_error_ = tj3GetErrorStr(h);
		return false;
	}
	tj3Set(h, TJPARAM_FASTDCT, 1);
	int sw = TJSCALED(w, sf);
	int sh = TJSCALED(hh, sf);
	if(sw <= 0 || sh <= 0) {
		last_error_ = "bad JPEG size";
		return false;
	}
	ImageBuffer ib(sw, sh);
	// Upp::RGBA is b, g, r, a in memory on little endian hosts.
	int r = tj3Decompress8(h, (const unsigned char*)~jpeg, jpeg.GetCount(),
	                       (unsigned char*)~ib, sw * (int)sizeof(RGBA), TJPF_BGRA);
	if(r < 0 && tj3GetErrorCode(h) == TJERR_FATAL) {
		last_error_ = tj3GetErrorStr(h);
		return false;
	}
	// TJERR_WARNING (e.g. a truncated frame) still produces a usable image.
	ib.SetKind(IMAGE_OPAQUE);
	out = ib;
	last_error_.Clear();
	return true;
}

#else

FastJpegDecoder::FastJpegDecoder() {}
FastJpegDecoder::~FastJpegDecoder() {}

Size FastJpegDecoder::GetSize(const String& jpeg)
{
	StringStream ss(jpeg);
	JPGRaster r;
	if(!r.Open(ss)) {
		last_error_ = "not a JPEG";
		return Null;
	}
	return r.GetSize();
}

bool FastJpegDecoder::Decode(const String& jpeg, Image& out, int scale_denom)
{
	out = JPGRaster().LoadString(jpeg);
	if(IsNull(out)) {
		last_error_ = "JPEG decode failed";
		return false;
	}
	if(scale_denom > 1)
		out = Rescale(out, (out.GetWidth() + scale_denom - 1) / scale_denom,
		                   (out.GetHeight() + scale_denom - 1) / scale_denom);
	return true;
}

#endif

bool FastJpegSelfTest(String& failure)
{
	if(FastJpegDecoder::ScaleFor(Size(1920, 1080), Size(960, 540)) != 2) {
		failure = "ScaleFor 1920x1080 -> 960x540";
		return false;
	}
	if(FastJpegDecoder::ScaleFor(Size(1920, 1080), Size(961, 540)) != 1) {
		failure = "ScaleFor 1920x1080 -> 961x540";
		return false;
	}
	if(FastJpegDecoder::ScaleFor(Size(1920, 1080), Size(200, 100)) != 8) {
		failure = "ScaleFor 1920x1080 -> 200x100";
		return false;
	}
	FastJpegDecoder d;
	Image img;
	if(d.Decode("not a jpeg", img)) {
		failure = "Decode accepted garbage";
		return false;
	}
	return true;
}

}
