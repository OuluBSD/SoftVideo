// VideoServerCheck: VideoServerCore without hardware.
//
//   bin/VideoServerCheck                 all checks
//   bin/VideoServerCheck --video FILE    also run FileVideoSource on FILE (needs a build
//                                        with flagFFMPEG; skipped otherwise)

#include <Core/Core.h>
#include <Draw/Draw.h>
#include <plugin/jpg/jpg.h>
#include <VideoCore/VideoCore.h>
#include <VideoServerCore/VideoServerCore.h>

using namespace Upp;

static int failures = 0;

static void Check(bool ok, const String& what)
{
	Cout() << (ok ? "  ok   " : "  FAIL ") << what << "\n";
	if(!ok)
		failures++;
}

static String SmallJpeg(Color c, int w = 64, int h = 48)
{
	ImageBuffer ib(w, h);
	Fill(ib, c, ib.GetLength());
	return JPGEncoder().Quality(90).SaveString(Image(ib));
}

// Raw protocol helpers for what the VideoCore client does not expose.
static bool PutU32(TcpSocket& s, uint32 v) { return s.PutAll(&v, 4); }
static bool GetU32(TcpSocket& s, uint32& v) { return s.GetAll(&v, 4); }

static bool Poll(TcpSocket& s, uint32 last_id, uint32& id, String& data, bool v2 = false)
{
	uint32 size = 0;
	if(!PutU32(s, last_id) || !GetU32(s, id) || !GetU32(s, size))
		return false;
	if(v2) {
		int64 pts, loop;
		if(!s.GetAll(&pts, 8) || !s.GetAll(&loop, 8))
			return false;
	}
	data = size ? s.GetAll(size) : String();
	return data.GetCount() == (int)size;
}

static bool ListenSomewhere(VideoFrameServer& server)
{
	for(int port = 28950; port < 29000; port++)
		if(server.Listen(port))
			return true;
	return false;
}

// A source with scripted frames: even rounds new, odd rounds held.
struct ScriptSource : VideoSource {
	int    round = 0;
	String GetName() const override { return "script"; }
	bool   Open() override { return true; }
	bool   Grab(VideoSourceFrame& f, VideoFrameStore& store) override {
		int r = round++;
		if(r == 5) { error_ = "scripted failure"; return false; }
		if(r % 2) { f.held = true; return true; }
		ImageBuffer ib(64, 48);
		Fill(ib, r == 0 ? LtRed() : LtBlue(), ib.GetLength());
		f.image = ib;
		f.pts_ms = 1000 + 40 * r;
		f.loop = 0;
		f.timecode = true;
		return true;
	}
};

static void CheckHelpers()
{
	Cout() << "[1] helpers\n";
	Rect r;
	Check(ParseScreenRect("10, 20, 300, 200", r) && r == RectC(10, 20, 300, 200), "ParseScreenRect x,y,w,h");
	Check(!ParseScreenRect("1,2,3", r) && !ParseScreenRect("0,0,0,10", r), "ParseScreenRect rejects bad input");
	Check(FormatVideoTimecode(3723004) == "VIDEO 01:02:03.004", "FormatVideoTimecode");
	Check(FormatVideoTimecode(-1) == "VIDEO --:--:--.---", "FormatVideoTimecode without PTS");
	byte px[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	String pkt = VideoServerYuvPacket(4, 1, px, 8);
	Check(pkt.GetCount() == 16 + 8 && pkt.StartsWith("YUV0") && *(const uint32*)~pkt.Mid(4, 4) == 4
	      && *(const uint32*)~pkt.Mid(12, 4) == 8, "YUV0 packet layout");
	Check(VideoFrameStoreSelfTest(), "review ring: nearest PTS and eviction");
}

static void CheckPump()
{
	Cout() << "[2] capture pump\n";
	VideoFrameStore store;
	ScriptSource src;
	VideoPumpConfig cfg;
	Check(VideoCapturePump::Step(src, store, cfg) && store.GetLatestId() == 1, "new frame is published");
	String data;
	int64 pts, loop;
	store.GetLatest(0, data, pts, loop);
	Image img = JPGRaster().LoadString(data);
	Check(img.GetSize() == Size(1920, 1080) && pts == 1000 && loop == 0, "rescaled to 1920x1080, PTS and loop kept");
	Check(VideoCapturePump::Step(src, store, cfg) && store.GetLatestId() == 1, "held frame is not published");
	cfg.no_touch = true;
	Check(VideoCapturePump::Step(src, store, cfg) && store.GetLatestId() == 2, "next frame is published");
	store.GetLatest(1, data, pts, loop);
	Check(JPGRaster().LoadString(data).GetSize() == Size(64, 48) && pts == 1080, "no-touch keeps the source size");
	VideoCapturePump::Step(src, store, cfg);
	VideoCapturePump::Step(src, store, cfg);
	Check(!VideoCapturePump::Step(src, store, cfg) && src.GetLastError() == "scripted failure", "source error stops the pump");

	RedVideoSource yuv(true);
	VideoCapturePump::Step(yuv, store, cfg);
	store.GetLatest(0, data, pts, loop);
	Check(data.StartsWith("YUV0") && data.GetCount() == 16 + 1920 * 1080 * 2 && pts == -1, "red YUV payload served as is");

	// Pump thread: a failing source clears the running flag.
	VideoFrameStore st2;
	st2.SetRunning(true);
	ImageVideoSource missing(AppendFileName(GetTempDirectory(), "no-such-image.png"));
	VideoCapturePump pump;
	pump.Start(missing, st2, cfg);
	pump.Wait();
	Check(!st2.IsRunning() && missing.GetLastError().StartsWith("Failed to load image source"), "pump thread stops on error");
}

static void CheckServer()
{
	Cout() << "[3] server with red source and VideoCore client\n";
	static VideoFrameStore store;   // detached client threads may still look at it
	store.SetRunning(true);
	VideoFrameServer server;
	if(!ListenSomewhere(server)) {
		Check(false, "listen on a local port");
		return;
	}
	Thread server_thread;
	server_thread.Run([&] { server.Run(store); });
	RedVideoSource red;
	VideoPumpConfig cfg;
	cfg.fps = 30;
	VideoCapturePump pump;
	pump.Start(red, store, cfg);

	String addr = "127.0.0.1:" + AsString(server.GetPort());
	{
		VsmVideoServerFrameSource client;
		client.SetWaitTimeoutMs(5000);
		bool opened = client.Open(addr);
		Check(opened, "VsmVideoServerFrameSource connects");
		VsmImageBuffer frame;
		int64 ts = 0;
		bool got = opened && client.ReadFrame(frame, ts);
		Check(got && frame.width == 1920 && frame.height == 1080, "frame is 1920x1080");
		if(got) {
			int x = 960, y = 540;
			Check(frame.Get(x, y, 0) > 200 && frame.Get(x, y, 1) < 60 && frame.Get(x, y, 2) < 60, "frame is red");
		}
		Check(client.UsesVideoServerProtocolV2(), "v2 negotiated");
		Check(client.GetLastVideoTimestampMs() == -1, "live source has no PTS (" + AsString(client.GetLastVideoTimestampMs()) + ")");
		uint32 first = client.GetLastServerFrameId();
		Check(got && client.ReadFrame(frame, ts) && client.GetLastServerFrameId() > first, "next read returns a newer frame");
		client.Close();
	}

	TcpSocket s;
	s.Timeout(5000);
	if(s.Connect("127.0.0.1", server.GetPort())) {
		uint32 id = 0, magic = 0, version = 0;
		String data;
		Check(Poll(s, 0, id, data) && id > 0 && data.StartsWith("\xff\xd8"), "v1 poll returns a JPEG");
		uint32 seen = id;
		Check(Poll(s, 0xFFFFFFF0u, id, data) && data.IsEmpty(), "v1 poll with a newer last_id returns no payload");
		PutU32(s, VIDEO_SERVER_V2_REQUEST_MAGIC); PutU32(s, 9);
		Check(GetU32(s, magic) && GetU32(s, version) && magic == VIDEO_SERVER_V2_REPLY_MAGIC && version == 0,
		      "v2 with an unknown version is refused (version 0)");
		Check(Poll(s, seen, id, data), "framing stays v1 after a refused v2");
		PutU32(s, VIDEO_SERVER_V3_REQUEST_MAGIC); PutU32(s, 3);
		Check(GetU32(s, magic) && GetU32(s, version) && version == 3, "v3 accepted");
		PutU32(s, VIDEO_SERVER_V3_REVIEW_MAGIC);
		int64 req[3] = { 0, -1, 0 };
		s.PutAll(req, sizeof(req));
		PutU32(s, 4);
		uint32 count = 99;
		Check(GetU32(s, magic) && GetU32(s, count) && magic == VIDEO_SERVER_V3_REVIEW_MAGIC && count == 0,
		      "review of a live source returns no frames");
	}
	else
		Check(false, "raw socket connects");
	s.Close();

	store.SetRunning(false);
	server_thread.Wait();
	pump.Wait();
	Check(true, "server and pump stop when the store stops");
}

static void CheckReviewAndPull()
{
	Cout() << "[4] review (v3) and video pull mode\n";
	static VideoFrameStore store;
	store.SetRunning(true);
	store.SetVideoPull(true);
	store.Publish(SmallJpeg(LtRed()), 1000, 0);
	store.Publish(SmallJpeg(LtGreen()), 1040, 0);
	store.Publish(SmallJpeg(LtBlue()), 1080, 0);
	store.Publish(SmallJpeg(Yellow()), 1040, 1);
	VideoFrameServer server;
	if(!ListenSomewhere(server)) {
		Check(false, "listen on a local port");
		return;
	}
	Thread server_thread;
	server_thread.Run([&] { server.Run(store); });

	VsmVideoServerFrameSource client;
	Vector<VsmVideoServerFrameSource::ReviewFrame> frames;
	bool opened = client.Open("127.0.0.1:" + AsString(server.GetPort()));
	Check(opened && client.RequestTargetedReview(1045, 0, 50, 2, frames), "targeted review request");
	Check(frames.GetCount() == 2 && frames[0].video_timestamp_ms == 1040 && frames[0].video_loop == 0
	      && frames[1].video_timestamp_ms == 1080, "nearest frames of the requested loop, closest first");
	Check(frames.GetCount() == 2 && frames[0].image.width == 64, "review frames decode");
	client.Close();

	TcpSocket s;
	s.Timeout(5000);
	s.Connect("127.0.0.1", server.GetPort());
	uint32 id = 0;
	String data;
	Check(!store.TakeVideoPullPermit(), "no permit before a client has the newest frame");
	Check(Poll(s, 0, id, data) && id == 4 && !store.TakeVideoPullPermit(), "fetching the newest frame grants nothing yet");
	Check(Poll(s, 4, id, data) && data.IsEmpty() && store.TakeVideoPullPermit(), "asking again for id 4 grants one advance");
	Check(!store.TakeVideoPullPermit(), "the permit is used once");
	Check(Poll(s, 4, id, data) && !store.TakeVideoPullPermit(), "no second grant for the same id");
	store.Publish(SmallJpeg(White()), 1120, 1);
	Check(Poll(s, 4, id, data) && id == 5 && Poll(s, 5, id, data) && store.TakeVideoPullPermit(), "a new frame can be granted again");
	s.Close();

	store.SetRunning(false);
	server_thread.Wait();
}

static void CheckVideoFile(String path)
{
	Cout() << "[5] video file source\n";
	VideoFrameStore store;
	VideoFileSourceConfig vc;
	vc.path = AppendFileName(GetTempDirectory(), "no-such-video.mp4");
	FileVideoSource missing(vc);
	Check(!missing.Open() && missing.GetLastError().StartsWith("Failed to open video source"), "missing file is reported");
	String made;
	if(path.IsEmpty() && VideoFfmpegPipe::HasFfmpeg()) {
		// 2 s at 10 fps, made by ffmpeg: decoded through the ffmpeg backend
		made = AppendFileName(GetTempDirectory(), "videoservercheck-" + AsString(GetTickCount()) + ".mp4");
		String cmd = "ffmpeg -nostdin -v error -y -f lavfi -i testsrc=size=160x120:rate=10:duration=2 -pix_fmt yuv420p "
		             + VideoFfmpegPipe::ShellQuote(made);
		if(system(cmd) == 0 && FileExists(made))
			path = made;
	}
	if(path.IsEmpty()) {
		Cout() << "  skip real file (no ffmpeg; pass --video FILE)\n";
		return;
	}
	vc.path = path;
	vc.speed = 0.5;
	FileVideoSource half(vc);
	if(!half.Open()) {
		Cout() << "  skip real file: " << half.GetLastError() << "\n";
		return;
	}
	VideoPumpConfig cfg;
	VideoCapturePump::Step(half, store, cfg);
	VideoCapturePump::Step(half, store, cfg);
	VideoCapturePump::Step(half, store, cfg);
	Check(store.GetLatestId() == 2, "speed 0.5 publishes every other round");
	String data;
	int64 pts, loop;
	store.GetLatest(0, data, pts, loop);
	Check(pts >= 0 && loop == 0 && JPGRaster().LoadString(data).GetSize() == Size(1920, 1080), "PTS, loop and size");

	VideoFrameStore pull_store;
	pull_store.SetVideoPull(true);
	vc.speed = 1;
	FileVideoSource pulled(vc);
	pulled.Open();
	VideoCapturePump::Step(pulled, pull_store, cfg);
	VideoCapturePump::Step(pulled, pull_store, cfg);
	Check(pull_store.GetLatestId() == 1, "pull mode: first frame, then hold");
	uint32 id = pull_store.GetLatest(1, data, pts, loop);
	VideoCapturePump::Step(pulled, pull_store, cfg);
	Check(id == 1 && pull_store.GetLatestId() == 2, "pull mode: a consumed frame lets the source advance");

	if(made.GetCount()) {
		// the generated clip has 20 frames: the 21st read loops
		VideoFileSourceConfig lc;
		lc.path = made;
		FileVideoSource looped(lc);
		VideoFrameStore ls;
		bool ok = looped.Open();
		VideoSourceFrame f;
		for(int i = 0; ok && i < 21; i++) {
			f.Clear();
			ok = looped.Grab(f, ls);
		}
		Check(ok && f.loop == 1 && f.pts_ms == 0 && looped.GetFps() == 10, "ffmpeg backend loops the file (loop "
		      + AsString(f.loop) + ", pts " + AsString(f.pts_ms) + ")");
		lc.start_ms_set = true;
		lc.start_ms = 1500;
		FileVideoSource seeked(lc);
		f.Clear();
		Check(seeked.Open() && seeked.Grab(f, ls) && f.pts_ms == 1500, "start offset gives the PTS (" + AsString(f.pts_ms) + ")");
		DeleteFile(made);
	}
}

static void CheckPatternAndY4m()
{
	Cout() << "[6] pattern source, RGB helpers, Y4M output\n";
	Vector<byte> rgb;
	for(int i = 0; i < 4 * 2; i++) { rgb.Add((byte)(i * 10)); rgb.Add((byte)(i * 10 + 1)); rgb.Add((byte)(i * 10 + 2)); }
	Image img = ImageFromRgb24(rgb.Begin(), 4, 2);
	Vector<byte> back;
	ImageToRgb24(img, back);
	Check(img.GetSize() == Size(4, 2) && img[0][1].r == 10 && img[0][1].g == 11 && img[0][1].b == 12 && back == rgb,
	      "RGB24 <-> Image round trip");

	Check(GetVideoInputKind("a/b.mp4") == VIDEO_INPUT_FILE && GetVideoInputKind("rtmp://h/live/x") == VIDEO_INPUT_URL
	      && GetVideoInputKind("lavfi:testsrc") == VIDEO_INPUT_LAVFI && GetVideoInputKind("/dev/video0") == VIDEO_INPUT_DEVICE,
	      "video input kinds");
	VideoFileSourceConfig bad;
	bad.path = "x.mp4";
	bad.backend = "nonsense";
	String err;
	Check(FileVideoSource::PickBackend(bad, err).IsEmpty() && err.GetCount(), "unknown backend is refused");

	PatternVideoSource pat(Size(160, 90), 25);
	VideoFrameStore store;
	VideoSourceFrame a, b;
	Check(pat.Open() && pat.Grab(a, store) && pat.Grab(b, store) && a.image.GetSize() == Size(160, 90)
	      && a.image != b.image && pat.GetFps() == 25, "pattern frames have the size and differ");
	VideoFrameStore pst;
	VideoPumpConfig cfg;
	cfg.no_touch = true;
	Check(VideoCapturePump::Step(pat, pst, cfg) && pst.GetLatestId() == 1, "pattern frame goes through the pump");

	Image dec;
	VideoSourceFrame jf;
	jf.payload = SmallJpeg(LtBlue(), 32, 24);
	Check(VideoSourceFrameToImage(jf, dec) && dec.GetSize() == Size(32, 24), "JPEG payload decodes to an Image");
	VideoSourceFrame yf;
	yf.payload = VideoServerYuvPacket(2, 1, (const unsigned char*)"abcd", 4);
	Check(!VideoSourceFrameToImage(yf, dec), "YUV payload is not decoded");

	StringStream ss;
	VideoY4mOptions yo;
	yo.fps = 25;
	yo.max_frames = 3;
	yo.paced = false;
	PatternVideoSource p2(Size(8, 4), 25);
	p2.Open();
	int n = WriteVideoY4m(ss, p2, yo, nullptr, nullptr, nullptr, err);
	String y = ss.GetResult();
	String head = "YUV4MPEG2 W8 H4 F25:1 Ip A1:1 C444\n";
	Check(n == 3 && err.IsEmpty() && y.StartsWith(head) && y.GetCount() == head.GetCount() + 3 * (6 + 8 * 4 * 3)
	      && y.Find("FRAME\n", head.GetCount()) == head.GetCount(), "Y4M: header and three 4:4:4 frames");

	PlaybackRateControl rate;
	rate.RequestStep(2);   // paused, two steps queued
	StringStream s2;
	yo.max_frames = 2;
	PatternVideoSource p3(Size(8, 4), 25);
	p3.Open();
	n = WriteVideoY4m(s2, p3, yo, nullptr, &rate, nullptr, err);
	Check(n == 2 && rate.IsPaused() && rate.GetPendingSteps() == 0, "Y4M: paused output advances by steps");
}

CONSOLE_APP_MAIN
{
	String video;
	const Vector<String>& args = CommandLine();
	for(int i = 0; i < args.GetCount(); i++)
		if(args[i] == "--video" && i + 1 < args.GetCount())
			video = args[++i];

	CheckHelpers();
	CheckPump();
	CheckServer();
	CheckReviewAndPull();
	CheckVideoFile(video);
	CheckPatternAndY4m();

	if(failures) {
		Cout() << failures << " check(s) FAILED\n";
		SetExitCode(1);
	}
	else
		Cout() << "ALL VideoServerCheck checks passed\n";
}
