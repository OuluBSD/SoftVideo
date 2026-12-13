// Platform capture: screen (X11 / GDI) and camera (Media Foundation / V4L2 through VideoCapture).
// Windows headers must come before Core (same order as the original single-file VideoServer).
#ifdef _WIN32
// U++ Core renames CY while it includes windows.h; do the same so these headers
// also work when Core came first (e.g. if this file ends up in a blitz unit).
#define CY win32_CY_
#define _WINSOCKAPI_
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#undef CY
#endif

#include "VideoServerCore.h"
#include <plugin/jpg/jpg.h>

#ifdef PLATFORM_LINUX
#include <VideoCapture/VideoCapture.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

namespace Upp {

#ifdef _WIN32

static String GetGuidName(const GUID& guid) {
	if (guid == MFVideoFormat_RGB32) return "RGB32";
	if (guid == MFVideoFormat_RGB24) return "RGB24";
	if (guid == MFVideoFormat_YUY2)  return "YUY2";
	if (guid == MFVideoFormat_MJPG)  return "MJPEG";
	if (guid == MFVideoFormat_NV12)  return "NV12";
	if (guid == MFMediaType_Video)   return "Video";

	const RPC_WSTR *pStr = nullptr;
	String s = "Unknown GUID";
	if (UuidToStringW(&guid, (RPC_WSTR*)&pStr) == RPC_S_OK) {
		s = WString((const wchar_t*)pStr).ToString();
		RpcStringFreeW((RPC_WSTR*)&pStr);
	}
	return s;
}

static void DumpMediaType(IMFMediaType* pType) {
	GUID major, sub;
	pType->GetMajorType(&major);
	pType->GetGUID(MF_MT_SUBTYPE, &sub);
	UINT32 w, h;
	MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h);
	UINT32 num, den;
	MFGetAttributeRatio(pType, MF_MT_FRAME_RATE, &num, &den);

	Cout() << "  Type: " << GetGuidName(major) << "/" << GetGuidName(sub) << "\n";
	Cout() << "  Size: " << w << "x" << h << "\n";
	if (den > 0) Cout() << "  FPS:  " << (double)num / den << "\n";
}

class WinMFCapture {
	enum PixelFormat {
		PIXEL_RGB32,
		PIXEL_RGB24,
		PIXEL_NV12
	};

	IMFSourceReader* reader = nullptr;
	Size size;
	int  stride = 0;
	int  bpp = 4;
	PixelFormat pixel_format = PIXEL_RGB32;
	bool opened = false;

public:
	WinMFCapture() {}
	virtual ~WinMFCapture() { Close(); }

	Size GetSize() const { return size; }

	static Vector<String> GetDeviceList() {
		Vector<String> list;
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		MFStartup(MF_VERSION);
		IMFAttributes* attrs = nullptr;
		if (SUCCEEDED(MFCreateAttributes(&attrs, 1))) {
			if (SUCCEEDED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
				IMFActivate** devices = nullptr;
				UINT32 count = 0;
				if (SUCCEEDED(MFEnumDeviceSources(attrs, &devices, &count))) {
					for (UINT32 i = 0; i < count; i++) {
						WCHAR* name = nullptr;
						UINT32 nameLen = 0;
						if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &nameLen))) {
							list.Add(String(name));
							CoTaskMemFree(name);
						} else list.Add("Unknown Device " + AsString(i));
						devices[i]->Release();
					}
					CoTaskMemFree(devices);
				}
			}
			attrs->Release();
		}
		MFShutdown();
		CoUninitialize();
		return list;
	}

	bool Open(int deviceIndex = 0) {
		if (opened) return true;
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		MFStartup(MF_VERSION);
		IMFAttributes* attrs = nullptr;
		MFCreateAttributes(&attrs, 1);
		attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
		IMFActivate** devices = nullptr;
		UINT32 count = 0;
		if (FAILED(MFEnumDeviceSources(attrs, &devices, &count)) || count == 0) {
			Cerr() << "No video devices found.\n";
			attrs->Release(); return false;
		}
		attrs->Release();
		if (deviceIndex >= (int)count) deviceIndex = 0;
		IMFMediaSource* source = nullptr;
		devices[deviceIndex]->ActivateObject(__uuidof(IMFMediaSource), reinterpret_cast<void**>(&source));
		for (UINT32 i = 0; i < count; ++i) devices[i]->Release();
		CoTaskMemFree(devices);
		IMFAttributes* readerAttrs = nullptr;
		MFCreateAttributes(&readerAttrs, 1);
		readerAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
		HRESULT hr = MFCreateSourceReaderFromMediaSource(source, readerAttrs, &reader);
		if (readerAttrs) readerAttrs->Release();
		source->Release();
		if (FAILED(hr)) { Cerr() << "Failed to create SourceReader.\n"; return false; }

		Cout() << "Negotiating media type...\n";
		IMFMediaType* pTargetType = nullptr;
		MFCreateMediaType(&pTargetType);
		pTargetType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
		pTargetType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
		MFSetAttributeSize(pTargetType, MF_MT_FRAME_SIZE, 1920, 1080);

		hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, pTargetType);
		pTargetType->Release();
		if (FAILED(hr)) Cout() << "Warning: Could not force RGB32, using device default.\n";

		IMFMediaType* pActualType = nullptr;
		if (SUCCEEDED(reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pActualType))) {
			DumpMediaType(pActualType);
			UINT32 w, h;
			MFGetAttributeSize(pActualType, MF_MT_FRAME_SIZE, &w, &h);
			size = Size(w, h);
			GUID sub;
			pActualType->GetGUID(MF_MT_SUBTYPE, &sub);
			if (sub == MFVideoFormat_RGB24) {
				pixel_format = PIXEL_RGB24;
				bpp = 3;
			}
			else if (sub == MFVideoFormat_NV12) {
				pixel_format = PIXEL_NV12;
				bpp = 1;
			}
			else {
				pixel_format = PIXEL_RGB32;
				bpp = 4;
			}

			UINT32 s = 0;
			if (FAILED(pActualType->GetUINT32(MF_MT_DEFAULT_STRIDE, &s)))
				stride = pixel_format == PIXEL_NV12 ? size.cx : size.cx * bpp;
			else stride = (int)s;
			pActualType->Release();
		}

		Cout() << "Final format: " << size.cx << "x" << size.cy << " Stride: " << stride << " BPP: " << bpp << "\n";
		opened = true;
		return true;
	}

	void Close() {
		if (reader) { reader->Release(); reader = nullptr; }
		if (opened) { MFShutdown(); CoUninitialize(); }
		opened = false;
	}

	Image GrabFrame() {
		if (!opened || !reader) return Null;
		DWORD streamIndex = 0, flags = 0;
		LONGLONG timestamp = 0;
		IMFSample* sample = nullptr;

		// Try a few times because first samples might be null/ticks
		for (int i = 0; i < 10; i++) {
			HRESULT hr = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIndex, &flags, &timestamp, &sample);
			if (FAILED(hr)) return Null;
			if (sample) break;
			Sleep(10);
		}

		if (!sample) return Null;

		IMFMediaBuffer* buffer = nullptr;
		sample->ConvertToContiguousBuffer(&buffer);
		if (!buffer) { sample->Release(); return Null; }
		BYTE* data = nullptr;
		DWORD curLen = 0;
		buffer->Lock(&data, nullptr, &curLen);

		ImageBuffer ib(size);
		int abs_stride = abs(stride);
		bool bottom_up = stride < 0;

		if (pixel_format == PIXEL_NV12) {
			const byte* y_plane = data;
			const byte* uv_plane = data + abs_stride * size.cy;
			for (int y = 0; y < size.cy; y++) {
				const byte* y_row = y_plane + y * abs_stride;
				const byte* uv_row = uv_plane + (y >> 1) * abs_stride;
				RGBA* dst_row = ib[y];
				for (int x = 0; x < size.cx; x++) {
					int yv = (int)y_row[x] - 16;
					int u = (int)uv_row[(x & ~1) + 0] - 128;
					int v = (int)uv_row[(x & ~1) + 1] - 128;
					int c = max(yv, 0);
					dst_row[x].r = (byte)minmax((298 * c + 409 * v + 128) >> 8, 0, 255);
					dst_row[x].g = (byte)minmax((298 * c - 100 * u - 208 * v + 128) >> 8, 0, 255);
					dst_row[x].b = (byte)minmax((298 * c + 516 * u + 128) >> 8, 0, 255);
					dst_row[x].a = 255;
				}
			}
		}
		else {
			for (int y = 0; y < size.cy; y++) {
				const byte* src_row = data + (bottom_up ? (size.cy - 1 - y) : y) * abs_stride;
				RGBA* dst_row = ib[y];
				if (pixel_format == PIXEL_RGB32) {
					for (int x = 0; x < size.cx; x++) {
						dst_row[x].r = src_row[x * 4 + 2];
						dst_row[x].g = src_row[x * 4 + 1];
						dst_row[x].b = src_row[x * 4 + 0];
						dst_row[x].a = 255;
					}
				} else {
					for (int x = 0; x < size.cx; x++) {
						dst_row[x].r = src_row[x * 3 + 2];
						dst_row[x].g = src_row[x * 3 + 1];
						dst_row[x].b = src_row[x * 3 + 0];
						dst_row[x].a = 255;
					}
				}
			}
		}
		buffer->Unlock();
		buffer->Release();
		sample->Release();
		return ib;
	}
};

static Rect GetWinVirtualScreenRect()
{
	int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
	int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
	int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
	int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	return RectC(x, y, w, h);
}

static Image CaptureWinScreenFrame(const Rect& rect)
{
	if(rect.IsEmpty())
		return Null;

	const int w = rect.GetWidth();
	const int h = rect.GetHeight();

	HDC screen_dc = GetDC(NULL);
	if(!screen_dc)
		return Null;

	HDC mem_dc = CreateCompatibleDC(screen_dc);
	if(!mem_dc) {
		ReleaseDC(NULL, screen_dc);
		return Null;
	}

	BITMAPINFO bi;
	memset(&bi, 0, sizeof(bi));
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h; // top-down
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;

	void* pixels = nullptr;
	HBITMAP dib = CreateDIBSection(screen_dc, &bi, DIB_RGB_COLORS, &pixels, NULL, 0);
	if(!dib || !pixels) {
		if(dib) DeleteObject(dib);
		DeleteDC(mem_dc);
		ReleaseDC(NULL, screen_dc);
		return Null;
	}

	HGDIOBJ old = SelectObject(mem_dc, dib);
	BOOL ok = BitBlt(mem_dc, 0, 0, w, h, screen_dc, rect.left, rect.top, SRCCOPY | CAPTUREBLT);

	Image out = Null;
	if(ok) {
		ImageBuffer ib(w, h);
		const byte* src = (const byte*)pixels;
		for(int y = 0; y < h; y++) {
			const byte* s = src + y * w * 4;
			RGBA* d = ib[y];
			for(int x = 0; x < w; x++) {
				d[x].b = s[x * 4 + 0];
				d[x].g = s[x * 4 + 1];
				d[x].r = s[x * 4 + 2];
				d[x].a = 255;
			}
		}
		ib.SetKind(IMAGE_OPAQUE);
		out = ib;
	}

	SelectObject(mem_dc, old);
	DeleteObject(dib);
	DeleteDC(mem_dc);
	ReleaseDC(NULL, screen_dc);
	return out;
}
#endif

#ifdef PLATFORM_LINUX
static byte ChannelFromMask(unsigned long pixel, unsigned long mask)
{
	if(mask == 0)
		return 0;
	unsigned long v = pixel & mask;
	int shift = 0;
	while(((mask >> shift) & 1) == 0 && shift < 63)
		shift++;
	v >>= shift;
	unsigned long maxv = mask >> shift;
	if(maxv == 0)
		return 0;
	return (byte)((v * 255 + maxv / 2) / maxv);
}

static Image CaptureX11Frame(::Display* dpy, ::Window root, const Rect& rect)
{
	if(!dpy || rect.IsEmpty())
		return Null;

	XImage* ximg = XGetImage(dpy, root, rect.left, rect.top, rect.GetWidth(), rect.GetHeight(), AllPlanes, ZPixmap);
	if(!ximg)
		return Null;

	ImageBuffer ib(rect.GetWidth(), rect.GetHeight());
	for(int y = 0; y < rect.GetHeight(); y++) {
		RGBA* row = ib[y];
		for(int x = 0; x < rect.GetWidth(); x++) {
			unsigned long px = XGetPixel(ximg, x, y);
			row[x].r = ChannelFromMask(px, ximg->red_mask);
			row[x].g = ChannelFromMask(px, ximg->green_mask);
			row[x].b = ChannelFromMask(px, ximg->blue_mask);
			row[x].a = 255;
		}
	}
	ib.SetKind(IMAGE_OPAQUE);
	XDestroyImage(ximg);
	return Image(ib);
}
#endif

// ---------------------------------------------------------------------------
// ScreenGrabber

struct ScreenGrabber::Impl {
#ifdef PLATFORM_LINUX
	::Display* display = nullptr;
	::Window   root = 0;
#endif
};

ScreenGrabber::ScreenGrabber()  { impl_.Create(); }
ScreenGrabber::~ScreenGrabber() { Close(); }

bool ScreenGrabber::IsSupported()
{
#if defined(PLATFORM_LINUX) || defined(_WIN32)
	return true;
#else
	return false;
#endif
}

bool ScreenGrabber::Open(bool has_rect, const Rect& rect)
{
	Close();
	error_.Clear();
#if defined(PLATFORM_LINUX)
	impl_->display = XOpenDisplay(nullptr);
	if(!impl_->display) {
		error_ = "Failed to open X11 display for --source screen";
		return false;
	}
	int sn = DefaultScreen(impl_->display);
	impl_->root = RootWindow(impl_->display, sn);
	rect_ = RectC(0, 0, DisplayWidth(impl_->display, sn), DisplayHeight(impl_->display, sn));
#elif defined(_WIN32)
	rect_ = GetWinVirtualScreenRect();
#else
	error_ = "--source screen is not supported on this platform";
	return false;
#endif
	if(has_rect)
		rect_ &= rect;
	if(rect_.IsEmpty()) {
		error_ = "Screen capture rect is empty";
		Close();
		return false;
	}
	return true;
}

void ScreenGrabber::Close()
{
#ifdef PLATFORM_LINUX
	if(impl_ && impl_->display) {
		XCloseDisplay(impl_->display);
		impl_->display = nullptr;
	}
#endif
}

Image ScreenGrabber::Grab()
{
#if defined(PLATFORM_LINUX)
	return CaptureX11Frame(impl_->display, impl_->root, rect_);
#elif defined(_WIN32)
	return CaptureWinScreenFrame(rect_);
#else
	return Null;
#endif
}

// ---------------------------------------------------------------------------
// CameraVideoSource

struct CameraVideoSource::Impl {
#if defined(_WIN32)
	WinMFCapture cap;
#elif defined(PLATFORM_LINUX)
	MjpegCapture cap;
	uint32       last_id = 0;
#endif
};

CameraVideoSource::CameraVideoSource(int device_index)
{
	cfg_.index = device_index;
}

CameraVideoSource::CameraVideoSource(const CameraVideoConfig& cfg) : cfg_(cfg) {}

int CameraVideoSource::GetFps() const
{
#if defined(PLATFORM_LINUX)
	if(impl_) {
		int f = impl_->cap.GetFps();
		return f > 0 ? f : cfg_.fps;
	}
#endif
	return cfg_.fps;
}

CameraVideoSource::~CameraVideoSource()
{
	Close();
}

Vector<String> CameraVideoSource::GetDeviceList()
{
	Vector<String> out;
#if defined(_WIN32)
	Vector<String> devices = WinMFCapture::GetDeviceList();
	for(int i = 0; i < devices.GetCount(); i++)
		out.Add(AsString(i) + ": " + devices[i]);
#elif defined(PLATFORM_LINUX)
	// --device takes N of /dev/videoN; list that number, not the list position.
	for(const VideoCaptureDevice& d : ListVideoCaptureDevices()) {
		String n = d.path.StartsWith("/dev/video") ? d.path.Mid(10) : d.path;
		out.Add(n + ": " + d.GetLabel());
	}
#endif
	return out;
}

bool CameraVideoSource::Open()
{
	Close();
	impl_.Create();
	error_.Clear();
	info_.Clear();
#if defined(_WIN32)
	if(!impl_->cap.Open(cfg_.index)) {
		error_ = "Failed to open device.";
		return false;
	}
	return true;
#elif defined(PLATFORM_LINUX)
	VideoCaptureConfig cfg;
	cfg.device = cfg_.device.GetCount() ? cfg_.device : "/dev/video" + AsString(cfg_.index);
	cfg.width = cfg_.size.cx;
	cfg.height = cfg_.size.cy;
	cfg.fps = cfg_.fps;
	if(!impl_->cap.Start(cfg)) {
		error_ = impl_->cap.GetLastError();
		return false;
	}
	Size sz = impl_->cap.GetSize();
	info_ << "Camera format: MJPEG " << sz.cx << "x" << sz.cy;
	return true;
#else
	error_ = "--source camera is not supported on this platform";
	return false;
#endif
}

void CameraVideoSource::Close()
{
	if(!impl_)
		return;
#if defined(_WIN32)
	impl_->cap.Close();
#elif defined(PLATFORM_LINUX)
	impl_->cap.Stop();
#endif
	impl_.Clear();
}

bool CameraVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	if(!impl_) {
		error_ = "camera is not open";
		return false;
	}
#if defined(_WIN32)
	frame.image = impl_->cap.GrabFrame();   // an empty frame just publishes nothing
	return true;
#elif defined(PLATFORM_LINUX)
	VideoPacket pkt;
	if(!impl_->cap.WaitLatest(pkt, impl_->last_id, 5000)) {
		error_ = "Failed to capture MJPEG frame from camera";
		return false;
	}
	impl_->last_id = pkt.id;
	frame.payload = pkt.data;
	return true;
#else
	error_ = "--source camera is not supported on this platform";
	return false;
#endif
}

Image CameraVideoSource::GrabImage()
{
	if(!impl_ && !Open())
		return Null;
#if defined(_WIN32)
	return impl_->cap.GrabFrame();
#elif defined(PLATFORM_LINUX)
	VideoPacket pkt;
	if(!impl_->cap.WaitLatest(pkt, impl_->last_id, 5000))
		return Null;
	impl_->last_id = pkt.id;
	return JPGRaster().LoadString(pkt.data);
#else
	return Null;
#endif
}

}
