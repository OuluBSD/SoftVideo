// VideoServer: command line front end of VideoServerCore.
// Argument parsing, validation and the one-shot modes (self test, test capture,
// delayed capture, device list) live here; serving is VideoServerCore.

#include <Core/Core.h>
#include <Draw/Draw.h>
#include <VideoCore/VideoCore.h>
#include <VideoServerCore/VideoServerCore.h>
#include <plugin/jpg/jpg.h>

using namespace Upp;

struct LocalCommandLineArguments {
	int port = VIDEO_SERVER_DEFAULT_PORT;
	int fps = 10;
	int device_idx = 0;
	String source = "camera";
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

	void Parse(const Vector<String>& args) {
		for(int i = 0; i < args.GetCount(); i++) {
			if(args[i] == "--port" && i + 1 < args.GetCount()) { port = StrInt(args[i+1]); i++; }
			else if(args[i] == "--fps" && i + 1 < args.GetCount()) { fps = StrInt(args[i+1]); i++; }
			else if(args[i] == "--device" && i + 1 < args.GetCount()) { device_idx = StrInt(args[i+1]); i++; }
			else if(args[i] == "--source" && i + 1 < args.GetCount()) { source = ToLower(args[i+1]); i++; }
			else if(args[i] == "--image" && i + 1 < args.GetCount()) { image_path = args[i+1]; i++; }
			else if(args[i] == "--image-dir" && i + 1 < args.GetCount()) { image_dir = args[i+1]; i++; }
			else if(args[i] == "--video" && i + 1 < args.GetCount()) { video_path = args[i+1]; i++; }
			else if(args[i] == "--video-start-ms" && i + 1 < args.GetCount()) { video_start_ms = ScanInt64(args[i+1]); video_start_ms_set = true; i++; }
			else if(args[i] == "--video-work-dir" && i + 1 < args.GetCount()) { video_work_dir = args[i+1]; i++; }
			else if(args[i] == "--ffmpeg" && i + 1 < args.GetCount()) { ffmpeg = args[i+1]; i++; }
			else if(args[i] == "--screen-rect" && i + 1 < args.GetCount()) { screen_rect = args[i+1]; i++; }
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
			else if(args[i] == "--help" || args[i] == "-h") show_help = true;
		}
		if(source != "camera" && source != "red" && source != "image" && source != "image-dir" && source != "screen" && source != "video")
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
		       << "  --source <camera|red|image|image-dir|screen|video>\n"
		       << "                   Set frame source (default: camera)\n"
		       << "  --device <idx>   Set the capture device index (default: 0)\n"
		       << "  --image <path>   Source image path (required when --source image)\n"
		       << "  --image-dir <path>  Directory source for --source image-dir\n"
		       << "  --video <path>   Video file source for --source video (decoded in-process via libavcodec, loops forever)\n"
		       << "  --video-start-ms <ms>  Seek video source before its first served frame\n"
		       << "  --video-work-dir <dir>  Deprecated/ignored (no longer extracts frames to disk)\n"
		       << "  --ffmpeg <exe>   Deprecated/ignored (no external ffmpeg subprocess is used)\n"
		       << "  --screen-rect <x,y,w,h>  Screen region (default: full screen)\n"
		       << "  --port <port>    Set the server port (default: 8082)\n"
		       << "  --fps <fps>      Set the target FPS (default: 10)\n"
		       << "  --self-test      Capture one frame from selected source and exit\n"
		       << "  --test-capture   Capture one frame, save to bin/test_capture.jpg, and exit\n"
		       << "  --capture-after <seconds>\n"
		       << "                   Wait, capture one camera frame, save to bin/delayed_capture.jpg, and exit\n"
		       << "  --red-test       Alias for --source red\n"
		       << "  --wire-format <mjpeg|yuv>  Payload format for streaming (default: mjpeg)\n"
		       << "  --no-touch       Skip rescale/extra transforms when possible\n"
		       << "  --stats          Print capture payload stats once per second\n"
		       << "  --speed <factor> --source video only: decouple content advance rate from\n"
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
		       << "  --help, -h       Show this help message\n";
	}
};

static bool SaveCapture(const String& name, const Image& img, int quality, String& path)
{
	path = AppendFileName(GetFileDirectory(GetExeFilePath()), name);
	return JPGEncoder().Quality(quality).SaveFile(path, img);
}

static One<VideoSource> MakeSource(const LocalCommandLineArguments& cla, bool has_screen_rect, const Rect& screen_rect)
{
	One<VideoSource> src;
	if(cla.source == "red")
		src.Create<RedVideoSource>(cla.wire_format == "yuv");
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
		vc.speed = cla.speed;
		src.Create<FileVideoSource>(vc);
	}
	else
		src.Create<CameraVideoSource>(cla.device_idx);
	return src;
}

CONSOLE_APP_MAIN {
	LocalCommandLineArguments cla;
	cla.Parse(CommandLine());
	if (cla.show_help) { cla.PrintHelp(); return; }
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
#ifdef _WIN32
		if(!FileExists(cla.video_path)) {
			Cerr() << "Video file does not exist: " << cla.video_path << "\n";
			return;
		}
#else
		Cerr() << "--source video (libavcodec decoding) is only supported on Windows in this build\n";
		return;
#endif
	}

	if (cla.self_test) {
		Image img;
		if(cla.source == "red")
			img = MakeRedImage(1920, 1080, true);
		else if(cla.source == "image")
			img = StreamRaster::LoadFileAny(cla.image_path);
		else if(cla.source == "image-dir")
			img = StreamRaster::LoadFileAny(image_dir_files[0]);
		else if(cla.source == "video") {
			VsmVideoFileFrameSource decoder;
			String derr;
			if(!decoder.Open(cla.video_path)
			   || (cla.video_start_ms_set && !decoder.SeekMs(cla.video_start_ms))
			   || (cla.video_start_ms_set ? !ReadVideoFrameAtOrAfter(decoder, cla.video_start_ms, img, derr)
			                            : !decoder.NextFrame(img, derr))) {
				if(derr.IsEmpty()) derr = decoder.GetLastError();
				Cerr() << "Self-test failed: " << derr << "\n";
				Exit(1);
			}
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
			CameraVideoSource cam(cla.device_idx);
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
