#include "VideoServer.h"

#include <signal.h>
#ifdef PLATFORM_POSIX
#include <unistd.h>
#endif

namespace Upp {

static volatile sig_atomic_t s_live_stop = 0;

static void LiveStopSignal(int)
{
	s_live_stop = 1;
}

void CloseInheritedDescriptors()
{
#ifdef PLATFORM_POSIX
	// A supervisor (web portal) may have forked us with its listening sockets still open:
	// drop everything except stdio before any source is opened, so that this process
	// never keeps somebody else's port alive.
	for(int fd = 3; fd < 1024; fd++)
		close(fd);
#endif
}

static String JsonText(const String& s)
{
	String r;
	for(char c : s)
		if(c != '"' && c != '\\' && (byte)c >= 32)
			r.Cat(c);
	return r;
}

int RunLiveMode(VideoSource& source, const LiveModeConfig& lc)
{
	LiveStreamConfig cfg = lc.live;
#ifdef PLATFORM_POSIX
	pid_t parent = getppid();
#endif
	VideoFrameStore store;   // sources need one; nothing reads it
	Image first;
	{
		VideoSourceFrame f;
		int64 end = msecs() + 10000;
		while(first.IsEmpty()) {
			if(!source.Grab(f, store)) {
				Cerr() << "VideoServer: cannot read the first frame: " << source.GetLastError() << "\n";
				return 2;
			}
			if(!VideoSourceFrameToImage(f, first) && (f.payload.GetCount() || msecs() > end)) {
				Cerr() << "VideoServer: the source gives no decodable frames\n";
				return 2;
			}
		}
	}
	int fps = source.GetFps() > 0 ? source.GetFps() : lc.fallback_fps;
	cfg.width = first.GetWidth();
	cfg.height = first.GetHeight();
	cfg.fps = fps > 0 ? fps : 25;

	PlaybackRateControl rate(lc.speed > 0 ? lc.speed : 1.0);
	Mutex rate_mu;   // guards rate against the control hook (client threads)
	FrameRetentionRing ring(max(cfg.fps * 5, 60));
	LiveStreamServer live;
	String desc = lc.source_desc;
	desc.Replace("\\", "/");
	desc = JsonText(desc);
	live.SetControlHandler([&](const String& cmd, const VectorMap<String, String>& args) -> String {
		Mutex::Lock __(rate_mu);
		bool ok = true;
		String err;
		if(cmd == "speed") {
			double v = StrDbl(args.Get("value", String("1")));
			if(v < 0.1 || v > 8.0) { ok = false; err = "speed must be 0.1 .. 8"; }
			else rate.SetSpeedFactor(v);
		}
		else if(cmd == "preset")
			rate.StepPreset(StrInt(args.Get("dir", String("1"))) >= 0 ? +1 : -1);
		else if(cmd == "pause")
			rate.SetPaused(true);
		else if(cmd == "resume")
			rate.SetPaused(false);
		else if(cmd == "step")
			rate.RequestStep(clamp(StrInt(args.Get("n", String("1"))), 1, 60));
		else if(cmd != "info") {
			ok = false;
			err = "unknown command";
		}
		String j;
		j << "{\"ok\":" << (ok ? "true" : "false");
		if(!ok) j << ",\"error\":\"" << err << "\"";
		j << ",\"speed\":" << Format("%.2f", rate.GetSpeedFactor())
		  << ",\"paused\":" << (rate.IsPaused() ? "true" : "false")
		  << ",\"pending_steps\":" << rate.GetPendingSteps()
		  << ",\"source\":\"" << desc << "\"}";
		return j;
	});
	if(!live.Start(ring, cfg)) {
		Cerr() << "VideoServer: live server failed to start: " << live.GetLastError() << "\n";
		return 1;
	}
	Cout() << "VideoServer: live stream up (" << cfg.width << "x" << cfg.height << " @ " << cfg.fps << " fps)\n";
	if(cfg.rtmp_port) Cout() << "  RTMP     " << live.GetRtmpUrl("localhost") << "\n";
	if(cfg.http_port) {
		if(cfg.flv) Cout() << "  HTTP-FLV " << live.GetHttpFlvUrl("localhost") << "\n";
		if(cfg.mjpeg) Cout() << "  MJPEG    " << live.GetMjpegUrl("localhost") << "\n";
		if(cfg.hls) Cout() << "  HLS      " << live.GetHlsUrl("localhost") << "\n";
		Cout() << "  status   http://localhost:" << cfg.http_port << "/status   page: http://localhost:" << cfg.http_port << "/\n";
	}
	Cout().Flush();

#ifdef PLATFORM_POSIX
	// SIGINT / SIGTERM end the loop, so the encoder stops and the HLS directory is removed.
	signal(SIGINT, LiveStopSignal);
	signal(SIGTERM, LiveStopSignal);
#endif
	Size size = first.GetSize();
	Image last = first;
	bool have_first = true;
	uint32 id = 0;
	int64 produced = 0;
	int64 t_start = msecs();
	int64 next_report = t_start + 5000;
	int64 next_frame = msecs();
	while(!s_live_stop) {
		if(lc.duration_s > 0 && msecs() - t_start >= (int64)lc.duration_s * 1000)
			break;
#ifdef PLATFORM_POSIX
		if(lc.exit_with_parent && getppid() != parent) {
			Cout() << "VideoServer: parent process exited, stopping\n";
			break;
		}
#endif
		int64 now = msecs();
		if(now < next_frame) {
			Sleep((int)min<int64>(next_frame - now, 20));
			continue;
		}
		bool hold;
		{
			Mutex::Lock __(rate_mu);
			hold = rate.IsPaused() && !rate.ConsumeStep();
		}
		if(hold) {
			next_frame = msecs() + 20;
			continue;
		}
		Image img;
		int64 pts = -1;
		if(have_first) {
			img = first;   // the frame read for the size goes out first
			have_first = false;
		}
		else {
			VideoSourceFrame f;
			if(!source.Grab(f, store)) {
				Cout() << "VideoServer: source ended";
				if(source.GetLastError().GetCount())
					Cout() << ": " << source.GetLastError();
				Cout() << "\n";
				break;
			}
			if(f.held)
				img = last;
			else if(!VideoSourceFrameToImage(f, img))
				img = Null;
			pts = f.pts_ms;
		}
		if(!img.IsEmpty()) {
			if(img.GetSize() != size)
				img = Rescale(img, size);
			last = img;
			VsmFrame vf;
			vf.width = size.cx;
			vf.height = size.cy;
			vf.channels = 3;
			vf.frame_id = ++id;
			vf.pts_ms = pts >= 0 ? pts : (int64)(id - 1) * 1000 / cfg.fps;
			ImageToRgb24(img, vf.data);
			ring.PushSwap(vf);
			produced++;
		}
		int interval;
		{
			Mutex::Lock __(rate_mu);
			interval = rate.GetAdjustedIntervalMs(1000 / cfg.fps);
		}
		next_frame += interval;
		if(next_frame < msecs() - 200)
			next_frame = msecs();   // do not try to catch up after a stall
		if(msecs() >= next_report) {
			next_report += 5000;
			LiveStreamStats s = live.GetStats();
			Cout() << Format("live: %d frames in, ring %d/%d, viewers rtmp=%d flv=%d mjpeg=%d, enc latency avg %.0f ms\n",
			                 (int)produced, s.ring.count, s.ring.capacity, s.rtmp_clients, s.http_flv_clients, s.mjpeg_clients,
			                 s.encode_latency_avg_ms);
			Cout().Flush();
		}
	}
	String hls_dir = live.GetHlsDir();
	live.Stop();
	if(cfg.hls_dir.IsEmpty() && hls_dir.GetCount())
		DeleteFolderDeep(hls_dir);   // a temporary directory LiveStreamServer made
	if(s_live_stop)
		Cout() << "VideoServer: stopped\n";
	return 0;
}

}
