#ifndef _VideoLive_LiveStream_h_
#define _VideoLive_LiveStream_h_

#include <functional>

namespace Upp {

// Live broadcast of a FrameRetentionRing to external players and the web.
// POSIX only: elsewhere Start() fails with "supported on POSIX systems only".
//
//   FrameRetentionRing --(cursor reader)--> ffmpeg (x264 + mjpeg) --> FLV hub --> RTMP clients   rtmp://host:PORT/live/pattern
//                                                                             \-> HTTP-FLV       http://host:PORT/live/pattern.flv
//                                                       \--> MJPEG hub -------> HTTP MJPEG       http://host:PORT/live/pattern.mjpeg
//                                                       \--> HLS segments ----> HTTP HLS         http://host:PORT/live/pattern/index.m3u8
//
// RTMP (play side), the HTTP server and the FLV/MJPEG fan-out are implemented natively; ffmpeg is used
// only as the video encoder. Every client has its own bounded queue: a slow client first loses data
// (it is resynchronized on the next key frame) and is disconnected when its socket stalls, so one
// bad player never delays the others.

struct LiveStreamConfig {
	int    width = 640;
	int    height = 360;
	int    fps = 25;
	int    rtmp_port = 1935;        // 0 = RTMP disabled
	int    http_port = 8088;        // 0 = HTTP (FLV/MJPEG/HLS/status) disabled
	String app = "live";
	String stream = "pattern";   // VideoServer --source pattern; SkylarkManager VideoFeedApp signs tokens for this name
	bool   flv = true;              // FLV hub (needed for RTMP and HTTP-FLV)
	bool   mjpeg = true;
	bool   hls = true;
	String hls_dir;                 // default: a fresh directory under the temp path
	int    bitrate_kbps = 1500;
	int    max_client_queue = 250;  // FLV tags queued per client before it is resynchronized
	int    send_timeout_ms = 2000;  // a client that cannot accept data this long is disconnected
	int    client_sndbuf = 0;       // SO_SNDBUF for client sockets (0 = system default)
	String ffmpeg = "ffmpeg";
	String bind_ip;                 // listen address, empty = all interfaces ("127.0.0.1" keeps the server private)
	String token_secret;            // non-empty: every HTTP route needs ?t=<expiry>.<hmac> (see MakeLiveToken)
};

// Access token for the HTTP routes: "<unix expiry>.<hex HMAC-SHA256(secret, "videofeed:<app>/<stream>:<expiry>")>".
// A web portal that has authenticated the user issues it; the live server only verifies it.
String MakeLiveToken(const String& secret, const String& app, const String& stream, int64 expiry_unix);
bool   CheckLiveToken(const String& secret, const String& app, const String& stream, const String& token, int64 now_unix);

// Control hook: GET/POST /<app>/control?cmd=...&... -> JSON string. Called from client threads.
typedef std::function<String(const String& cmd, const VectorMap<String, String>& args)> LiveControlFn;

struct LiveStreamStats {
	bool    running = false;
	int64   uptime_ms = 0;
	int64   frames_fed = 0;            // frames written to the encoder
	int64   frames_skipped_ring = 0;   // frames the ring evicted before the feeder could read them
	int64   frames_bad = 0;            // frames refused because of size / format mismatch
	int64   flv_video_tags = 0;
	int64   flv_bytes = 0;
	int64   mjpeg_frames = 0;
	int64   hls_segments = 0;
	int     rtmp_clients = 0;
	int     http_flv_clients = 0;
	int     mjpeg_clients = 0;
	int64   clients_total = 0;
	int64   slow_resyncs = 0;          // times a client queue overflowed and was resynchronized
	int64   tags_dropped = 0;
	int64   slow_disconnects = 0;
	double  encode_latency_avg_ms = 0; // frame written to ffmpeg -> video tag out of ffmpeg
	int64   encode_latency_max_ms = 0;
	int64   encode_latency_last_ms = 0;
	FrameRingStats ring;
	String  ToJson() const;
};

class LiveStreamServer {
public:
	LiveStreamServer();
	~LiveStreamServer();

	void SetControlHandler(LiveControlFn fn);      // before Start()
	bool Start(FrameRetentionRing& ring, const LiveStreamConfig& cfg);
	void Stop();
	bool IsRunning() const;
	String GetLastError() const;

	// true once the encoder has produced its first video tag (players can connect and get video)
	bool WaitReady(int timeout_ms);

	LiveStreamStats GetStats() const;
	String GetRtmpUrl(const String& host = "127.0.0.1") const;
	String GetHttpFlvUrl(const String& host = "127.0.0.1") const;
	String GetMjpegUrl(const String& host = "127.0.0.1") const;
	String GetHlsUrl(const String& host = "127.0.0.1") const;
	String GetHlsDir() const;

	// Protocol unit tests, then (end_to_end) live tests with ffprobe / ffmpeg / mpv / curl.
	static bool RunSelfTest(bool end_to_end = true);

	struct Impl;
private:
	One<Impl> impl_;
};

}

#endif
