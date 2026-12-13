#include "VideoServerCore.h"

namespace Upp {

// BT.601 limited range, 4:4:4 planes.
static void ImageToY4m444(const Image& img, Vector<byte>& out)
{
	int n = img.GetLength();
	out.SetCount(n * 3);
	byte *Y = out.Begin(), *U = Y + n, *V = U + n;
	const RGBA* p = ~img;
	for(int i = 0; i < n; i++, p++) {
		int r = p->r, g = p->g, b = p->b;
		int y = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
		int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
		int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
		Y[i] = (byte)clamp(y, 16, 235);
		U[i] = (byte)clamp(u, 16, 240);
		V[i] = (byte)clamp(v, 16, 240);
	}
}

int WriteVideoY4m(Stream& out, VideoSource& source, const VideoY4mOptions& opt,
                  const std::atomic<bool>* running, PlaybackRateControl* rate, Mutex* rate_lock,
                  String& error)
{
	auto locked = [&](auto fn) {
		if(rate_lock) {
			Mutex::Lock __(*rate_lock);
			return fn();
		}
		return fn();
	};
	int fps = opt.fps > 0 ? opt.fps : 25;
	VideoFrameStore store;   // sources need one; nothing reads it
	Size size(0, 0);
	Image last;
	Vector<byte> yuv;
	int written = 0;
	int64 next_due = msecs();
	error.Clear();
	while(!running || running->load()) {
		if(opt.max_frames > 0 && written >= opt.max_frames)
			break;
		if(rate) {
			bool hold = locked([&] { return rate->IsPaused() && !rate->ConsumeStep(); });
			if(hold) {
				Sleep(20);
				next_due = msecs();
				continue;
			}
		}
		VideoSourceFrame f;
		if(!source.Grab(f, store)) {
			error = source.GetLastError();
			if(error.IsEmpty()) error = "source ended";
			break;
		}
		Image img;
		if(f.held && !last.IsEmpty())
			img = last;
		else if(!VideoSourceFrameToImage(f, img)) {
			if(f.payload.GetCount()) {
				error = "the source payload cannot be decoded (YUV wire format?)";
				break;
			}
			continue;   // nothing this round
		}
		if(size.cx == 0) {
			size = img.GetSize();
			out << "YUV4MPEG2 W" << size.cx << " H" << size.cy << " F" << fps << ":1 Ip A1:1 C444\n";
		}
		if(img.GetSize() != size)
			img = Rescale(img, size);
		last = img;
		ImageToY4m444(img, yuv);
		out << "FRAME\n";
		out.Put(yuv.Begin(), yuv.GetCount());
		out.Flush();
		if(out.IsError()) {
			error = "output stream error";
			break;
		}
		written++;
		if(opt.paced) {
			int interval = rate ? locked([&] { return rate->GetAdjustedIntervalMs(1000 / fps); }) : 1000 / fps;
			next_due += interval;
			int64 now = msecs();
			if(next_due < now - 200)
				next_due = now;   // do not try to catch up after a stall
			else if(next_due > now)
				Sleep((int)(next_due - now));
		}
	}
	return written;
}

namespace {
struct TcpOutStream : Stream {
	TcpSocket& s;
	TcpOutStream(TcpSocket& s) : s(s) { style = STRM_WRITE; }
	void _Put(int c) override         { char ch = (char)c; if(!s.PutAll(&ch, 1)) SetError(); }
	void _Put(const void *d, dword n) override { if(!s.PutAll(d, n)) SetError(); }
	bool IsOpen() const override      { return true; }
};
}

bool RunVideoY4mServer(int port, VideoSource& source, const VideoY4mOptions& opt, int max_clients,
                       const std::atomic<bool>* running, PlaybackRateControl* rate, Mutex* rate_lock)
{
	TcpSocket server;
	if(!server.Listen(port, 5))
		return false;
	server.Timeout(200);
	int clients = 0;
	while((!running || running->load()) && (max_clients <= 0 || clients < max_clients)) {
		TcpSocket client;
		if(!client.Accept(server))
			continue;
		clients++;
		client.Timeout(5000);
		TcpOutStream out(client);
		String error;
		int n = WriteVideoY4m(out, source, opt, running, rate, rate_lock, error);
		if(error.GetCount() && error != "output stream error")
			Cerr() << "y4m: " << error << " after " << n << " frames\n";
		client.Close();
	}
	return true;
}

}
