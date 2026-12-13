// VideoServer: command line front end of VideoServerCore and VideoLive.
// Argument parsing, validation and the one-shot modes (self test, test capture,
// delayed capture, device list) live here; serving is VideoServerCore, --live is
// Live.cpp over VideoLive.

#include "VideoServer.h"
#include <plugin/jpg/jpg.h>

using namespace Upp;

struct LocalCommandLineArguments {
	int port = VIDEO_SERVER_DEFAULT_PORT;
	int fps = 10;
	bool fps_set = false;
	int device_idx = 0;
	String device_path;          // --device /dev/videoN (Linux) or lavfi:<spec>
	Size size = Size(0, 0);      // --size WxH (camera, ffmpeg devices)
	String source = "camera";
	bool source_set = false;
	bool url = false;            // --url: network stream through ffmpeg, no looping
	String video_backend;
	String image_path;
	String image_dir;
	String video_path;
	int64 video_start_ms = 0;
	bool video_start_ms_set = false;
	String video_work_dir;
	String ffmpeg = "ffmpeg";
	String screen_rect;
	bool list_devices = false;
	bool show_help = false;
	bool self_test = false;
	bool test_capture = false;
	bool capture_after = false;
	int capture_after_seconds = 0;
	bool red_test = false;
	bool no_touch = false;
	bool stats = false;
	String wire_format = "mjpeg";
	bool debug = false;
	bool video_pull = false;
	String video_pull_trace;
	double speed = 1.0;
	int review_retention_ms = 15000;
	int review_memory_mb = 256;
	bool review_self_test = false;
	bool ring_test = false;
	bool live_test = false;
	bool stream_y4m = false;
	String y4m_out;
	int max_frames = 0;
	bool live = false;
	bool exit_with_parent = false;
	int duration_s = 0;
	LiveStreamConfig live_cfg;
	String bad_arg;

	static bool IsNumber(const String& s) {
		if(s.IsEmpty()) return false;
		for(char c : s) if(!IsDigit(c)) return false;
		return true;
	}
	void Imply(const char* src) {
		if(!source_set) source = src;
	}

	void Parse(const Vector<String>& args) {
		for(int i = 0; i < args.GetCount(); i++) {
			if(args[i] == "--port" && i + 1 < args.GetCount()) { port = StrInt(args[i+1]); i++; }
			else if(args[i] == "--fps" && i + 1 < args.GetCount()) { fps = StrInt(args[i+1]); fps_set = true; i++; }
			else if(args[i] == "--device" && i + 1 < args.GetCount()) {
				String d = args[++i];
				if(IsNumber(d)) device_idx = StrInt(d);
				else device_path = d;
				Imply("camera");
			}
			else if(args[i] == "--size" && i + 1 < args.GetCount()) {
				String v = args[++i];
				int x = v.Find('x');
				if(x > 0) size = Size(StrInt(v.Left(x)), StrInt(v.Mid(x + 1)));
				if(size.cx <= 0 || size.cy <= 0) bad_arg = "--size must be WxH, e.g. 640x480";
			}
			else if(args[i] == "--source" && i + 1 < args.GetCount()) { source = ToLower(args[i+1]); source_set = true; i++; }
			else if(args[i] == "--image" && i + 1 < args.GetCount()) { image_path = args[i+1]; Imply("image"); i++; }
			else if(args[i] == "--image-dir" && i + 1 < args.GetCount()) { image_dir = args[i+1]; Imply("image-dir"); i++; }
			else if(args[i] == "--video" && i + 1 < args.GetCount()) { video_path = args[i+1]; Imply("video"); i++; }
			else if(args[i] == "--url" && i + 1 < args.GetCount()) { video_path = args[i+1]; url = true; Imply("video"); i++; }
			else if(args[i] == "--video-backend" && i + 1 < args.GetCount()) { video_backend = ToLower(args[i+1]); i++; }
			else if(args[i] == "--video-start-ms" && i + 1 < args.GetCount()) { video_start_ms = ScanInt64(args[i+1]); video_start_ms_set = true; i++; }
			else if(args[i] == "--video-work-dir" && i + 1 < args.GetCount()) { video_work_dir = args[i+1]; i++; }
			else if(args[i] == "--ffmpeg" && i + 1 < args.GetCount()) { ffmpeg = args[i+1]; i++; }
			else if(args[i] == "--screen-rect" && i + 1 < args.GetCount()) { screen_rect = args[i+1]; Imply("screen"); i++; }
			else if(args[i] == "-l") list_devices = true;
			else if(args[i] == "--self-test") self_test = true;
			else if(args[i] == "--test-capture") test_capture = true;
			else if(args[i] == "--capture-after" && i + 1 < args.GetCount()) { capture_after = true; capture_after_seconds = max(0, StrInt(args[i+1])); i++; }
			else if(args[i] == "--red-test") { red_test = true; source = "red"; }
			else if(args[i] == "--no-touch") no_touch = true;
			else if(args[i] == "--stats") stats = true;
			else if(args[i] == "--wire-format" && i + 1 < args.GetCount()) { wire_format = ToLower(args[i+1]); i++; }
			else if(args[i] == "--debug") debug = true;
			else if(args[i] == "--video-pull") video_pull = true;
			else if(args[i] == "--video-pull-trace" && i + 1 < args.GetCount()) { video_pull_trace = args[i+1]; i++; }
			else if(args[i] == "--speed" && i + 1 < args.GetCount()) { speed = StrDbl(args[i+1]); i++; }
			else if(args[i] == "--review-retention-ms" && i + 1 < args.GetCount()) { review_retention_ms = StrInt(args[i+1]); i++; }
			else if(args[i] == "--review-memory-mb" && i + 1 < args.GetCount()) { review_memory_mb = StrInt(args[i+1]); i++; }
			else if(args[i] == "--review-self-test") review_self_test = true;
			else if(args[i] == "--ring-test") ring_test = true;
			else if(args[i] == "--live-test") live_test = true;
			else if(args[i] == "--stream-y4m") stream_y4m = true;
			else if(args[i] == "--y4m-out" && i + 1 < args.GetCount()) { y4m_out = args[i+1]; i++; }
			else if(args[i] == "--max-frames" && i + 1 < args.GetCount()) { max_frames = max(0, StrInt(args[i+1])); i++; }
			else if(args[i] == "--live") live = true;
			else if(args[i] == "--exit-with-parent") exit_with_parent = true;
			else if(args[i] == "--duration" && i + 1 < args.GetCount()) { duration_s = max(0, StrInt(args[i+1])); i++; }
			else if(args[i] == "--bind" && i + 1 < args.GetCount()) { live_cfg.bind_ip = args[i+1]; i++; }
			else if(args[i] == "--rtmp-port" && i + 1 < args.GetCount()) { live_cfg.rtmp_port = StrInt(args[i+1]); i++; }
			else if(args[i] == "--http-port" && i + 1 < args.GetCount()) { live_cfg.http_port = StrInt(args[i+1]); i++; }
			else if(args[i] == "--app" && i + 1 < args.GetCount()) { live_cfg.app = args[i+1]; i++; }
			else if(args[i] == "--stream" && i + 1 < args.GetCount()) { live_cfg.stream = args[i+1]; i++; }
			else if(args[i] == "--bitrate" && i + 1 < args.GetCount()) { live_cfg.bitrate_kbps = StrInt(args[i+1]); i++; }
			else if(args[i] == "--no-hls") live_cfg.hls = false;
			else if(args[i] == "--no-mjpeg") live_cfg.mjpeg = false;
			else if(args[i] == "--help" || args[i] == "-h") show_help = true;
		}
		if(device_path.StartsWith("lavfi:") && source == "camera") {
			// ffmpeg test device: decoded like a stream
			source = "video";
			video_path = device_path;
			url = true;
		}
		if(source != "camera" && source != "red" && source != "pattern" && source != "image" && source != "image-dir" && source != "screen" && source != "video")
			source = "camera";
		if (wire_format != "mjpeg" && wire_format != "yuv")
			wire_format = "mjpeg";
		if (!(speed > 0))
			speed = 1.0;
		if(video_start_ms < 0)
			video_start_ms = -1;
		review_retention_ms = max(0, review_retention_ms);
		review_memory_mb = max(0, review_memory_mb);
	}

	void PrintHelp() {
		Cout() << "VideoServer - Remote Video Capture Server\n\n"
		       << "Usage: VideoServer [options]\n\n"
		       << "Options:\n"
		       << "  -l               List available video capture devices\n"
		       << "  --source <camera|red|pattern|image|image-dir|screen|video>\n"
		       << "                   Set frame source (default: camera; --device, --image, --image-dir,\n"
		       << "                   --video, --url and --screen-rect imply theirs)\n"
		       << "  --device <idx|path|lavfi:spec>\n"
		       << "                   Capture device index (default: 0), a device path such as\n"
		       << "                   /dev/video0 (Linux), or an ffmpeg test source, e.g.\n"
		       << "                   lavfi:testsrc=size=320x240:rate=30\n"
		       << "  --size <WxH>     Capture size for --source camera (default: 1920x1080)\n"
		       << "  --image <path>   Source image path (required when --source image)\n"
		       << "  --image-dir <path>  Directory source for --source image-dir\n"
		       << "  --video <path>   Video file source (loops forever)\n"
		       << "  --url <url>      Network stream source (rtmp, http, rtsp: anything ffmpeg reads)\n"
		       << "  --video-backend <libavcodec|ffmpeg>\n"
		       << "                   Video decoder: in-process libavcodec (needs a FFMPEG build of\n"
		       << "                   VideoCore) or an ffmpeg child process (POSIX). Default: libavcodec\n"
		       << "                   when built in, else ffmpeg\n"
		       << "  --video-start-ms <ms>  Seek video source before its first served frame\n"
		       << "  --video-work-dir <dir>  Deprecated/ignored (no longer extracts frames to disk)\n"
		       << "  --ffmpeg <exe>   Deprecated/ignored (no external ffmpeg subprocess is used)\n"
		       << "  --screen-rect <x,y,w,h>  Screen region (default: full screen)\n"
		       << "  --port <port>    Set the server port (default: 8082)\n"
		       << "  --fps <fps>      Set the target FPS (default: 10). With --live or Y4M output also\n"
		       << "                   the camera's requested rate (default: 30) and the pace of\n"
		       << "                   sources without a native rate\n"
		       << "  --self-test      Capture one frame from selected source and exit\n"
		       << "  --test-capture   Capture one frame, save to bin/test_capture.jpg, and exit\n"
		       << "  --capture-after <seconds>\n"
		       << "                   Wait, capture one camera frame, save to bin/delayed_capture.jpg, and exit\n"
		       << "  --red-test       Alias for --source red\n"
		       << "  --wire-format <mjpeg|yuv>  Payload format for streaming (default: mjpeg)\n"
		       << "  --no-touch       Skip rescale/extra transforms when possible\n"
		       << "  --stats          Print capture payload stats once per second\n"
		       << "  --speed <factor> --live and Y4M: playback speed of any source. Wire protocol,\n"
		       << "                   --source video only: decouple content advance rate from\n"
		       << "                   --fps serving cadence (default: 1.0). At 0.2, the decoder\n"
		       << "                   advances (decodes a new frame) once every round(1/factor)\n"
		       << "                   serving iterations; other iterations re-serve the same\n"
		       << "                   already-encoded frame without bumping the frame id. Values\n"
		       << "                   > 1.0 fast-forward (advance more than once per iteration).\n"
		       << "  --debug          --source video only: print per-iteration diagnostics\n"
		       << "  --video-pull     --source video only: advance only after client consumption\n"
		       << "                   (decode ms, encode ms, advance-vs-held, loop count,\n"
		       << "                   source PTS position)\n"
		       << "  --review-retention-ms <ms>  Retain timestamped video frames for targeted review (default: 15000)\n"
		       << "  --review-memory-mb <MB>     Maximum retained review JPEG memory (default: 256)\n"
		       << "  --review-self-test          Verify bounded review-ring eviction and nearest-PTS lookup\n"
		       << "  --ring-test      FrameRetentionRing self test\n"
		       << "  --live-test      Live server self test, end to end (needs ffmpeg; uses curl, mpv, ffplay)\n"
		       << "\nPlayer output (YUV4MPEG2 4:4:4, paced at the source rate or --fps; --speed scales it):\n"
		       << "  --stream-y4m     Serve a Y4M stream on --port instead of the wire protocol\n"
		       << "                   (mpv tcp://127.0.0.1:PORT)\n"
		       << "  --y4m-out <file|fifo|->  Write a Y4M stream to a file, FIFO or stdout\n"
		       << "  --max-frames <N> Stop Y4M output after N frames (--stream-y4m: serve one client, then exit)\n"
		       << "\nLive broadcast (POSIX; ffmpeg encodes):\n"
		       << "  --live           Serve RTMP, HTTP-FLV, MJPEG, HLS, a status page and JSON control:\n"
		       << "                   rtmp://host:P/APP/STREAM, http://host:P/APP/STREAM.flv|.mjpeg|.jpg,\n"
		       << "                   http://host:P/APP/STREAM/index.m3u8, /status,\n"
		       << "                   /APP/control?cmd=speed&value=2|preset&dir=1|pause|resume|step&n=1|info\n"
		       << "  --rtmp-port <P>  RTMP port (default: 1935, 0 = off)\n"
		       << "  --http-port <P>  HTTP port (default: 8088, 0 = off)\n"
		       << "  --bind <ip>      Listen address (default: all interfaces). With the environment\n"
		       << "                   variable VSM_LIVE_SECRET set, every HTTP request needs a token\n"
		       << "  --app <name> --stream <name>  URL names (default: live / pattern)\n"
		       << "  --bitrate <kbps> H.264 bitrate (default: 1500)\n"
		       << "  --no-hls --no-mjpeg  Turn outputs off\n"
		       << "  --duration <s>   Stop after s seconds (default: run until stopped)\n"
		       << "  --exit-with-parent  Stop when the parent process exits\n"
		       << "  --help, -h       Show this help message\n";
	}
};

static bool SaveCapture(const String& name, const Image& img, int quality, String& path)
{
	path = AppendFileName(GetFileDirectory(GetExeFilePath()), name);
	return JPGEncoder().Quality(quality).SaveFile(path, img);
}

static One<VideoSource> MakeSource(const LocalCommandLineArguments& cla, bool has_screen_rect, const Rect& screen_rect,
                                   bool paced_speed = false)
{
	One<VideoSource> src;
	if(cla.source == "red")
		src.Create<RedVideoSource>(cla.wire_format == "yuv");
	else if(cla.source == "pattern")
		src.Create<PatternVideoSource>(cla.size.cx > 0 ? cla.size : Size(640, 360), cla.fps_set ? max(cla.fps, 1) : 25);
	else if(cla.source == "image")
		src.Create<ImageVideoSource>(cla.image_path);
	else if(cla.source == "image-dir")
		src.Create<ImageDirVideoSource>(cla.image_dir);
	else if(cla.source == "screen")
		src.Create<ScreenVideoSource>(has_screen_rect, screen_rect);
	else if(cla.source == "video") {
		VideoFileSourceConfig vc;
		vc.path = cla.video_path;
		vc.start_ms_set = cla.video_start_ms_set;
		vc.start_ms = cla.video_start_ms;
		vc.speed = paced_speed ? 1.0 : cla.speed;   // live/Y4M: speed is the pacing rate instead
		vc.loop = !cla.url;
		vc.backend = cla.video_backend;
		vc.size = cla.size;
		vc.fps = cla.fps_set ? cla.fps : 0;
		src.Create<FileVideoSource>(vc);
	}
	else {
		CameraVideoConfig cc;
		cc.index = cla.device_idx;
		cc.device = cla.device_path;
		if(cla.size.cx > 0)
			cc.size = cla.size;
		if(cla.fps_set && paced_speed)   // wire mode keeps the device rate (see issue: --fps)
			cc.fps = max(cla.fps, 1);
		src.Create<CameraVideoSource>(cc);
	}
	return src;
}

CONSOLE_APP_MAIN {
	LocalCommandLineArguments cla;
	cla.Parse(CommandLine());
	if (cla.show_help) { cla.PrintHelp(); return; }
	if(cla.bad_arg.GetCount()) {
		Cerr() << cla.bad_arg << "\n";
		Exit(2);
	}
	if(cla.ring_test) {
		SetExitCode(FrameRetentionRing::RunSelfTest() ? 0 : 1);
		return;
	}
	if(cla.live_test) {
		SetExitCode(LiveStreamServer::RunSelfTest(true) ? 0 : 1);
		return;
	}
	if(cla.live)
		CloseInheritedDescriptors();
	if(cla.review_self_test) {
		if(!VideoFrameStoreSelfTest()) {
			Cerr() << "review ring self-test failed\n";
			Exit(1);
		}
		Cout() << "review ring self-test PASS nearest and eviction\n";
		return;
	}
	if (cla.list_devices) {
		Vector<String> devices = CameraVideoSource::GetDeviceList();
		Cout() << "Available devices:\n";
		for (const String& d : devices) Cout() << d << "\n";
		return;
	}

	if(cla.source == "image" && cla.image_path.IsEmpty()) {
		Cerr() << "--image is required when --source image\n";
		return;
	}
	if(cla.source == "image-dir" && cla.image_dir.IsEmpty()) {
		Cerr() << "--image-dir is required when --source image-dir\n";
		return;
	}
	if(cla.source == "video" && cla.video_path.IsEmpty()) {
		Cerr() << "--video is required when --source video\n";
		return;
	}
	if(cla.video_start_ms_set && cla.source != "video") {
		Cerr() << "--video-start-ms is valid only with --source video\n";
		return;
	}
	if(cla.video_pull && cla.source != "video") { Cerr() << "--video-pull is valid only with --source video\n"; return; }
	if(cla.video_start_ms < 0) {
		Cerr() << "--video-start-ms must not be negative\n";
		return;
	}
	if(cla.source == "screen" && !ScreenGrabber::IsSupported()) {
		Cerr() << "--source screen is supported on Linux and Windows only\n";
		return;
	}
	Rect screen_rect_req;
	bool has_screen_rect_req = false;
	if(cla.source == "screen" && !cla.screen_rect.IsEmpty()) {
		if(!ParseScreenRect(cla.screen_rect, screen_rect_req)) {
			Cerr() << "Invalid --screen-rect: " << cla.screen_rect << "\n";
			return;
		}
		has_screen_rect_req = true;
	}
	Vector<String> image_dir_files;
	if(cla.source == "image-dir") {
		if(!CollectImageFiles(cla.image_dir, image_dir_files)) {
			Cerr() << "No image files found in --image-dir: " << cla.image_dir << "\n";
			return;
		}
	}
	else if(cla.source == "video") {
		if(!cla.url && GetVideoInputKind(cla.video_path) == VIDEO_INPUT_FILE && !FileExists(cla.video_path)) {
			Cerr() << "Video file does not exist: " << cla.video_path << "\n";
			return;
		}
		VideoFileSourceConfig vc;
		vc.path = cla.video_path;
		vc.backend = cla.video_backend;
		String err;
		if(FileVideoSource::PickBackend(vc, err).IsEmpty()) {
			Cerr() << "--source video: " << err << "\n";
			return;
		}
	}
	if(cla.device_path.GetCount() && cla.source == "camera") {
#ifndef PLATFORM_LINUX
		Cerr() << "--device takes a device index on this platform\n";
		return;
#endif
	}
	int modes = (cla.live ? 1 : 0) + (cla.stream_y4m ? 1 : 0) + (cla.y4m_out.GetCount() ? 1 : 0);
	if(modes > 1) {
		Cerr() << "--live, --stream-y4m and --y4m-out are separate modes; choose one\n";
		return;
	}
	if(modes && cla.wire_format == "yuv") {
		Cerr() << "--wire-format yuv applies to the wire protocol only\n";
		return;
	}

	if (cla.self_test) {
		Image img;
		if(cla.source == "red")
			img = MakeRedImage(1920, 1080, true);
		else if(cla.source == "pattern") {
			One<VideoSource> src = MakeSource(cla, false, Rect());
			VideoFrameStore st;
			VideoSourceFrame f;
			if(src->Open() && src->Grab(f, st))
				img = f.image;
		}
		else if(cla.source == "image")
			img = StreamRaster::LoadFileAny(cla.image_path);
		else if(cla.source == "image-dir")
			img = StreamRaster::LoadFileAny(image_dir_files[0]);
		else if(cla.source == "video") {
			One<VideoSource> src = MakeSource(cla, false, Rect());
			VideoFrameStore st;
			VideoSourceFrame f;
			if(!src->Open() || !src->Grab(f, st)) {
				Cerr() << "Self-test failed: " << src->GetLastError() << "\n";
				Exit(1);
			}
			img = f.image;
		}
		else if(cla.source == "screen") {
			ScreenGrabber screen;
			if(!screen.Open(has_screen_rect_req, screen_rect_req)) {
				Cerr() << "Self-test failed: " << screen.GetLastError() << "\n";
				Exit(1);
			}
			img = screen.Grab();
		}
		else if(cla.source == "camera") {
			CameraVideoConfig cc;
			cc.index = cla.device_idx;
			cc.device = cla.device_path;
			if(cla.size.cx > 0) cc.size = cla.size;
			CameraVideoSource cam(cc);
			img = cam.GrabImage();
			if(img.IsEmpty() && !cam.GetLastError().IsEmpty())
				Cerr() << cam.GetLastError() << "\n";
		}

		if(img.IsEmpty()) {
			Cerr() << "Self-test failed: could not capture frame from source '" << cla.source << "'\n";
			Exit(1);
		}

		String path;
		if(!SaveCapture("self_test_capture.jpg", img, 95, path)) {
			Cerr() << "Self-test failed: captured frame but failed to save " << path << "\n";
			Exit(1);
		}
		Cout() << "Self-test PASS source=" << cla.source
		       << " size=" << img.GetWidth() << "x" << img.GetHeight()
		       << " saved=" << path << "\n";
		return;
	}

	if (cla.test_capture) {
		#ifdef _WIN32
		CameraVideoSource cam(cla.device_idx);
		if (cam.Open()) {
			Image img = cam.GrabImage();
			if (!img.IsEmpty()) {
				String path;
				if (SaveCapture("test_capture.jpg", img, 100, path)) {
					Cout() << "Frame captured and saved to " << path << "\n";
				} else {
					Cerr() << "Failed to save JPEG to " << path << "\n";
				}
			} else {
				Cerr() << "Failed to grab frame.\n";
			}
			cam.Close();
		} else {
			Cerr() << "Failed to open device.\n";
		}
		#else
		Cout() << "Test capture not implemented for this platform.\n";
		#endif
		return;
	}

	if (cla.capture_after) {
		#ifdef _WIN32
		if(cla.source != "camera") {
			Cerr() << "--capture-after currently supports --source camera on Windows\n";
			Exit(1);
		}
		CameraVideoSource cam(cla.device_idx);
		if(!cam.Open()) {
			Cerr() << "Failed to open device.\n";
			Exit(1);
		}
		Cout() << "Waiting " << cla.capture_after_seconds << " seconds before capture...\n";
		Sleep(cla.capture_after_seconds * 1000);
		Image img = cam.GrabImage();
		cam.Close();
		if(img.IsEmpty()) {
			Cerr() << "Failed to grab delayed frame.\n";
			Exit(1);
		}
		String path;
		if(!SaveCapture("delayed_capture.jpg", img, 100, path)) {
			Cerr() << "Failed to save JPEG to " << path << "\n";
			Exit(1);
		}
		Cout() << "Delayed frame captured after " << cla.capture_after_seconds
		       << " seconds size=" << img.GetWidth() << "x" << img.GetHeight()
		       << " saved=" << path << "\n";
		#else
		Cout() << "Delayed capture not implemented for this platform.\n";
		#endif
		return;
	}

	if(modes) {
		One<VideoSource> source = MakeSource(cla, has_screen_rect_req, screen_rect_req, true);
		if(!source->Open()) {
			Cerr() << "VideoServer: cannot open source '" << cla.source << "': " << source->GetLastError() << "\n";
			Exit(2);
		}
		String info = source->GetOpenInfo();
		if(info.GetCount())
			(cla.y4m_out == "-" ? Cerr() : Cout()) << info << "\n";   // stdout may be the stream
		int fps = source->GetFps() > 0 ? source->GetFps() : max(cla.fps, 1);
		if(cla.live) {
			LiveModeConfig lc;
			lc.live = cla.live_cfg;
			lc.live.token_secret = GetEnv("VSM_LIVE_SECRET");   // env, not argv: not visible in the process list
			lc.duration_s = cla.duration_s;
			lc.fallback_fps = max(cla.fps, 1);
			lc.speed = cla.speed;
			lc.exit_with_parent = cla.exit_with_parent;
			lc.source_desc = cla.source;
			if(cla.source == "video") lc.source_desc << ":" << cla.video_path;
			else if(cla.source == "camera" && cla.device_path.GetCount()) lc.source_desc << ":" << cla.device_path;
			else if(cla.source == "image") lc.source_desc << ":" << cla.image_path;
			else if(cla.source == "image-dir") lc.source_desc << ":" << cla.image_dir;
			SetExitCode(RunLiveMode(*source, lc));
			return;
		}
		PlaybackRateControl rate(cla.speed);
		VideoY4mOptions yo;
		yo.fps = fps;
		yo.max_frames = cla.max_frames;
		if(cla.y4m_out.GetCount()) {
			// stdio, so that FIFOs (named pipes) and stdout work as well as regular files
			struct StdioOut : Stream {
				FILE *f;
				StdioOut(FILE *f) : f(f) { style = STRM_WRITE; }
				void _Put(int c) override { if(fputc(c, f) == EOF) SetError(); }
				void _Put(const void *d, dword n) override { if(fwrite(d, 1, n, f) != n) SetError(); }
				void Flush() override { if(fflush(f) != 0) SetError(); }
				bool IsOpen() const override { return true; }
			};
			FILE *fp = cla.y4m_out == "-" ? stdout : fopen(cla.y4m_out, "wb");
			if(!fp) {
				Cerr() << "VideoServer: cannot open " << cla.y4m_out << "\n";
				Exit(2);
			}
			StdioOut out(fp);
			String err;
			int n = WriteVideoY4m(out, *source, yo, nullptr, &rate, nullptr, err);
			fflush(fp);
			if(fp != stdout) fclose(fp);
			if(err.GetCount())
				Cerr() << "VideoServer: y4m output stopped after " << n << " frames: " << err << "\n";
			SetExitCode(n > 0 ? 0 : 3);
			return;
		}
		Cout() << "VideoServer: y4m stream on tcp://127.0.0.1:" << cla.port << "\n";
		Cout().Flush();
		// A finite stream (--max-frames) is served to one client, then the server exits;
		// an endless one serves clients one after another until the process is stopped.
		if(!RunVideoY4mServer(cla.port, *source, yo, cla.max_frames > 0 ? 1 : 0, nullptr, &rate, nullptr)) {
			Cerr() << "Failed to listen on port " << cla.port << "\n";
			Exit(1);
		}
		return;
	}

	// Client threads are detached and keep using the store until they notice the
	// shutdown, so it lives for the whole process.
	static VideoFrameStore store;
	store.SetReviewRetention(cla.review_retention_ms, (int64)cla.review_memory_mb * 1024 * 1024);
	store.SetVideoPull(cla.video_pull, cla.video_pull_trace);
	store.SetRunning(true);

	VideoFrameServer server;
	if (!server.Listen(cla.port)) { Cerr() << "Failed to listen on port " << cla.port << "\n"; return; }
	Cout() << "Video Server listening on port " << cla.port << "\n";
	Cout() << "Source: " << cla.source << ", wire format: " << cla.wire_format
	       << ", no-touch: " << (cla.no_touch ? "on" : "off") << "\n";
#ifdef PLATFORM_LINUX
	if(cla.source == "camera" && cla.wire_format == "yuv")
		Cout() << "Warning: Linux camera source sends MJPEG payloads; ignoring --wire-format yuv.\n";
#endif

	One<VideoSource> source = MakeSource(cla, has_screen_rect_req, screen_rect_req);
	VideoPumpConfig pump_cfg;
	pump_cfg.fps = cla.fps;
	pump_cfg.no_touch = cla.no_touch;
	pump_cfg.stats = cla.stats;
	pump_cfg.debug = cla.debug;
	VideoCapturePump pump;
	pump.Start(*source, store, pump_cfg);

	server.Run(store);
	pump.Wait();
	Cout() << "Video Server exiting.\n";
}
