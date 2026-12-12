#ifndef _FastJpeg_FastJpeg_h_
#define _FastJpeg_FastJpeg_h_

#include <Core/Core.h>
#include <Draw/Draw.h>

// FastJpeg: JPEG decoding for live video. Uses the TurboJPEG 3 API (SIMD,
// decodes straight into the Image pixel buffer, optional 1/2, 1/4, 1/8 DCT
// scaling, which is much cheaper than decoding at full size and rescaling).
// Without libturbojpeg (flagNOTURBOJPEG) it falls back to plugin/jpg at full size.
//
// A decoder object is not thread safe; use one per thread.

namespace Upp {

class FastJpegDecoder : NoCopy {
public:
	FastJpegDecoder();
	~FastJpegDecoder();

	// Image size without decoding. Null on error.
	Size   GetSize(const String& jpeg);
	// scale_denom: 1, 2, 4 or 8. The result is ceil(w / denom) x ceil(h / denom).
	bool   Decode(const String& jpeg, Image& out, int scale_denom = 1);
	String GetLastError() const { return last_error_; }

	// Largest denominator (1, 2, 4, 8) that still gives at least `target` pixels
	// in both directions, so the display can scale down from there with quality.
	static int ScaleFor(Size source, Size target);

private:
	void*  handle_ = nullptr;
	String last_error_;
};

bool FastJpegSelfTest(String& failure);

}

#endif
