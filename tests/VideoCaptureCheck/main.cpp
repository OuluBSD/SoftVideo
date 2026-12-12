#include <VideoCapture/VideoCapture.h>
#include <FastJpeg/FastJpeg.h>
#include <Draw/Draw.h>
#include <plugin/jpg/jpg.h>

using namespace Upp;

// Without arguments: hardware-free checks only.
// --list: print the devices as JSON.
// --device <path> [--frames N] [--size WxH] [--fps F]: capture from real hardware,
//   check that packets are JPEG images that decode, and report the rate.
CONSOLE_APP_MAIN
{
	const Vector<String>& args = CommandLine();
	String device;
	int frames = 60;
	VideoCaptureConfig cfg;
	bool list = false;
	String dump;      // --dump <dir>: save the first five packets for inspection
	for(int i = 0; i < args.GetCount(); i++) {
		if(args[i] == "--device" && i + 1 < args.GetCount())
			device = args[++i];
		else if(args[i] == "--frames" && i + 1 < args.GetCount())
			frames = max(1, StrInt(args[++i]));
		else if(args[i] == "--fps" && i + 1 < args.GetCount())
			cfg.fps = StrInt(args[++i]);
		else if(args[i] == "--size" && i + 1 < args.GetCount()) {
			Vector<String> wh = Split(args[++i], 'x');
			if(wh.GetCount() == 2) {
				cfg.width = StrInt(wh[0]);
				cfg.height = StrInt(wh[1]);
			}
		}
		else if(args[i] == "--list")
			list = true;
		else if(args[i] == "--dump" && i + 1 < args.GetCount())
			dump = args[++i];
		else {
			Cerr() << "unknown argument: " << args[i] << "\n";
			SetExitCode(2);
			return;
		}
	}

	String failure;
	if(!VideoCaptureSelfTest(failure)) {
		Cerr() << "FAIL self test: " << failure << "\n";
		SetExitCode(1);
		return;
	}
	if(!FastJpegSelfTest(failure)) {
		Cerr() << "FAIL FastJpeg self test: " << failure << "\n";
		SetExitCode(1);
		return;
	}
	{
		// Round trip: plugin/jpg encodes, FastJpeg decodes at full and half size.
		ImageBuffer ib(640, 360);
		for(int y = 0; y < 360; y++)
			for(int x = 0; x < 640; x++)
				ib[y][x] = Color(x * 255 / 639, y * 255 / 359, 128);
		Image src = ib;
		JPGEncoder enc(95);
		String jpeg = enc.SaveString(src);
		FastJpegDecoder dec;
		Image full, half;
		if(dec.GetSize(jpeg) != Size(640, 360) || !dec.Decode(jpeg, full) || full.GetSize() != Size(640, 360) ||
		   !dec.Decode(jpeg, half, 2) || half.GetSize() != Size(320, 180)) {
			Cerr() << "FAIL FastJpeg round trip: " << dec.GetLastError() << "\n";
			SetExitCode(1);
			return;
		}
		RGBA a = src[200][300], b = full[200][300];
		if(abs(a.r - b.r) > 8 || abs(a.g - b.g) > 8 || abs(a.b - b.b) > 8 || b.a != 255) {
			Cerr() << "FAIL FastJpeg pixel mismatch: " << Color(a) << " vs " << Color(b) << " alpha " << (int)b.a << "\n";
			SetExitCode(1);
			return;
		}
	}
	Cout() << "OK self test\n";

	if(list) {
		Vector<VideoCaptureDevice> devs = ListVideoCaptureDevices();
		Cout() << StoreAsJson(devs, true) << "\n";
	}

	if(device.IsEmpty())
		return;

	cfg.device = device;
	MjpegCapture cap;
	std::atomic<int> sink_count(0);
	int sink = cap.AddSink([&](const VideoPacket&) { sink_count++; });
	if(!cap.Start(cfg)) {
		Cerr() << "FAIL start " << device << ": " << cap.GetLastError() << "\n";
		SetExitCode(1);
		return;
	}
	Cout() << "capturing " << device << " " << cap.GetSize() << " requested fps " << cfg.fps
	       << " negotiated " << cap.GetFps() << "\n";

	uint32 last = 0;
	int got = 0;
	int decoded = 0;
	int64 decode_us = 0;
	FastJpegDecoder fast;
	int64 fast_us = 0, half_us = 0;
	int64 first_ts = 0, last_ts = 0;
	int64 t0 = msecs();
	while(got < frames) {
		VideoPacket p;
		if(!cap.WaitLatest(p, last, 3000)) {
			Cerr() << "FAIL no frame within 3 s: " << cap.GetLastError() << "\n";
			SetExitCode(1);
			return;
		}
		last = p.id;
		got++;
		if(dump.GetCount() && got <= 5) {
			RealizeDirectory(dump);
			SaveFile(AppendFileName(dump, Format("packet%02d.jpg", got)), p.data);
		}
		if(p.data.GetCount() < 4 || (byte)p.data[0] != 0xFF || (byte)p.data[1] != 0xD8) {
			Cerr() << "FAIL packet " << p.id << " is not a JPEG (" << p.data.GetCount() << " bytes)\n";
			if(dump.GetCount()) {
				RealizeDirectory(dump);
				SaveFile(AppendFileName(dump, "bad.bin"), p.data);
			}
			SetExitCode(1);
			return;
		}
		if(first_ts == 0)
			first_ts = p.ts_us;
		if(p.ts_us < last_ts) {
			Cerr() << "FAIL timestamp went backwards at packet " << p.id << "\n";
			SetExitCode(1);
			return;
		}
		last_ts = p.ts_us;
		if(got <= 5) {
			int64 a = usecs();
			Image img = StreamRaster::LoadStringAny(p.data);
			decode_us += usecs() - a;
			if(IsNull(img) || img.GetSize() != Size(p.width, p.height)) {
				Cerr() << "FAIL packet " << p.id << " does not decode to " << Size(p.width, p.height) << "\n";
				SetExitCode(1);
				return;
			}
			decoded++;
			Image f, h;
			a = usecs();
			bool ok = fast.Decode(p.data, f);
			fast_us += usecs() - a;
			a = usecs();
			ok = ok && fast.Decode(p.data, h, 2);
			half_us += usecs() - a;
			if(!ok || f.GetSize() != img.GetSize()) {
				Cerr() << "FAIL FastJpeg on packet " << p.id << ": " << fast.GetLastError() << "\n";
				SetExitCode(1);
				return;
			}
		}
	}
	int64 elapsed = msecs() - t0;
	cap.RemoveSink(sink);
	VideoCaptureStats st = cap.GetStats();
	cap.Stop();
	Cout() << "OK " << got << " newest-frame reads in " << elapsed << " ms; "
	       << "sink saw " << (int)sink_count << " packets; stats: " << st.ToString() << "\n";
	Cout() << "OK " << decoded << " decoded, " << (decode_us / max(1, decoded)) / 1000.0 << " ms per plugin/jpg decode, "
	       << (fast_us / max(1, decoded)) / 1000.0 << " ms FastJpeg full, "
	       << (half_us / max(1, decoded)) / 1000.0 << " ms FastJpeg 1/2\n";
	if(sink_count < got) {
		Cerr() << "FAIL sink saw fewer packets than the reader\n";
		SetExitCode(1);
	}
}
