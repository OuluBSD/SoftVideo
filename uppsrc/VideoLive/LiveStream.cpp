#include "VideoLive.h"

#ifdef PLATFORM_POSIX
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <deque>
#include <vector>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // macOS: SIGPIPE is ignored process-wide in Start()
#endif
#endif

namespace Upp {

#ifdef PLATFORM_POSIX
// ===========================================================================
// Low-level socket helpers (raw POSIX: poll()-based timeouts, SIGPIPE-free)
namespace {

int SockListen(int port, const String& bind_ip = String())
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if(fd < 0) return -1;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if(!bind_ip.IsEmpty() && inet_pton(AF_INET, bind_ip, &a.sin_addr) != 1) { close(fd); return -1; }
	a.sin_port = htons((uint16)port);
	if(bind(fd, (sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 32) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

// >0 = bytes, 0 = timeout, -1 = closed / error
int SockRecv(int fd, void *buf, int len, int timeout_ms)
{
	pollfd p;
	p.fd = fd;
	p.events = POLLIN;
	p.revents = 0;
	int r = poll(&p, 1, timeout_ms);
	if(r == 0) return 0;
	if(r < 0) return errno == EINTR ? 0 : -1;
	if(!(p.revents & (POLLIN | POLLHUP | POLLERR))) return 0;
	ssize_t n = recv(fd, buf, len, 0);
	if(n > 0) return (int)n;
	if(n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
	return -1;
}

// same as SockRecv for pipes (recv() would fail with ENOTSOCK)
int PipeRead(int fd, void *buf, int len, int timeout_ms)
{
	pollfd p;
	p.fd = fd;
	p.events = POLLIN;
	p.revents = 0;
	int r = poll(&p, 1, timeout_ms);
	if(r == 0) return 0;
	if(r < 0) return errno == EINTR ? 0 : -1;
	if(!(p.revents & (POLLIN | POLLHUP | POLLERR))) return 0;
	ssize_t n = read(fd, buf, len);
	if(n > 0) return (int)n;
	if(n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
	return -1;
}

bool SockRecvAll(int fd, void *buf, int len, int timeout_ms, const volatile bool *run = nullptr)
{
	byte *b = (byte *)buf;
	int64 deadline = msecs() + timeout_ms;
	while(len > 0) {
		if(run && !*run) return false;
		int64 left = deadline - msecs();
		if(left <= 0) return false;
		int n = SockRecv(fd, b, len, (int)min<int64>(left, 200));
		if(n < 0) return false;
		b += n;
		len -= n;
	}
	return true;
}

// 0 = ok, -1 = connection error, -2 = timeout (peer not draining its socket)
int SockSend(int fd, const void *buf, int len, int timeout_ms)
{
	const byte *b = (const byte *)buf;
	int64 deadline = msecs() + timeout_ms;
	while(len > 0) {
		int64 left = deadline - msecs();
		if(left <= 0) return -2;
		pollfd p;
		p.fd = fd;
		p.events = POLLOUT;
		p.revents = 0;
		int r = poll(&p, 1, (int)min<int64>(left, 200));
		if(r < 0 && errno != EINTR) return -1;
		if(r <= 0) continue;
		if(p.revents & (POLLERR | POLLHUP)) return -1;
		ssize_t n = send(fd, b, len, MSG_NOSIGNAL | MSG_DONTWAIT);
		if(n < 0) {
			if(errno == EAGAIN || errno == EINTR) continue;
			return -1;
		}
		b += n;
		len -= (int)n;
	}
	return 0;
}

inline int SockSend(int fd, const String& s, int timeout_ms) { return SockSend(fd, ~s, s.GetCount(), timeout_ms); }

void SockClose(int& fd)
{
	if(fd >= 0) {
		shutdown(fd, SHUT_RDWR);
		close(fd);
		fd = -1;
	}
}

// ===========================================================================
// AMF0 (the subset RTMP play needs)
struct AmfWriter {
	String s;
	void U8(int v) { s.Cat((char)v); }
	void Num(double d) {
		U8(0x00);
		uint64 u;
		memcpy(&u, &d, 8);
		for(int i = 7; i >= 0; i--) U8((int)((u >> (i * 8)) & 0xFF));
	}
	void Bool(bool b) { U8(0x01); U8(b ? 1 : 0); }
	void Str(const String& v) { U8(0x02); U8((v.GetCount() >> 8) & 0xFF); U8(v.GetCount() & 0xFF); s.Cat(v); }
	void Null() { U8(0x05); }
	void ObjBegin() { U8(0x03); }
	void Key(const String& k) { U8((k.GetCount() >> 8) & 0xFF); U8(k.GetCount() & 0xFF); s.Cat(k); }
	void ObjEnd() { U8(0); U8(0); U8(0x09); }
	void PStr(const char *k, const String& v) { Key(k); Str(v); }
	void PNum(const char *k, double v) { Key(k); Num(v); }
};

struct AmfReader {
	const byte *p;
	const byte *end;
	AmfReader(const String& d) : p((const byte *)~d), end((const byte *)~d + d.GetCount()) {}
	bool AtEnd() const { return p >= end; }
	bool Read(Value& v) {
		if(p >= end) return false;
		int t = *p++;
		switch(t) {
		case 0x00: {
			if(end - p < 8) return false;
			uint64 u = 0;
			for(int i = 0; i < 8; i++) u = (u << 8) | *p++;
			double d;
			memcpy(&d, &u, 8);
			v = d;
			return true;
		}
		case 0x01:
			if(p >= end) return false;
			v = (*p++ != 0);
			return true;
		case 0x02: {
			if(end - p < 2) return false;
			int n = (p[0] << 8) | p[1];
			p += 2;
			if(end - p < n) return false;
			v = String((const char *)p, n);
			p += n;
			return true;
		}
		case 0x03:
		case 0x08: {
			if(t == 0x08) { if(end - p < 4) return false; p += 4; }
			ValueMap m;
			for(;;) {
				if(end - p < 3) return false;
				int n = (p[0] << 8) | p[1];
				if(n == 0 && p[2] == 0x09) { p += 3; break; }
				p += 2;
				if(end - p < n) return false;
				String k((const char *)p, n);
				p += n;
				Value x;
				if(!Read(x)) return false;
				m.Set(k, x);
			}
			v = m;
			return true;
		}
		case 0x05:
		case 0x06:
			v = Null;
			return true;
		default:
			return false;
		}
	}
};

// ===========================================================================
// RTMP chunk stream
struct RtmpMessage {
	int    type = 0;
	uint32 ts = 0;
	uint32 stream_id = 0;
	String payload;
};

String RtmpEncodeMessage(int csid, uint32 ts, int type, uint32 stream_id, const String& payload, int chunk_size)
{
	String out;
	int total = payload.GetCount();
	int pos = 0;
	bool ext = ts >= 0xFFFFFF;
	bool first = true;
	do {
		int n = min(chunk_size, total - pos);
		if(first) {
			out.Cat((char)(csid & 0x3F));                          // fmt 0
			uint32 t = ext ? 0xFFFFFF : ts;
			out.Cat((char)(t >> 16)); out.Cat((char)(t >> 8)); out.Cat((char)t);
			out.Cat((char)(total >> 16)); out.Cat((char)(total >> 8)); out.Cat((char)total);
			out.Cat((char)type);
			out.Cat((char)stream_id); out.Cat((char)(stream_id >> 8)); out.Cat((char)(stream_id >> 16)); out.Cat((char)(stream_id >> 24)); // little endian
			first = false;
		}
		else
			out.Cat((char)(0xC0 | (csid & 0x3F)));                 // fmt 3 continuation
		if(ext) {
			out.Cat((char)(ts >> 24)); out.Cat((char)(ts >> 16)); out.Cat((char)(ts >> 8)); out.Cat((char)ts);
		}
		out.Cat(~payload + pos, n);
		pos += n;
	} while(pos < total);
	return out;
}

// Incremental chunk decoder: Feed() bytes, Next() returns complete messages.
class RtmpChunkDecoder {
public:
	void SetChunkSize(int n) { chunk_size = n > 0 ? n : 128; }
	int GetChunkSize() const { return chunk_size; }
	void Feed(const void *d, int n) { buf.Cat((const char *)d, n); }
	bool Next(RtmpMessage& m)
	{
		for(;;) {
			int pos = 0;
			int avail = buf.GetCount();
			if(avail < 1) return false;
			const byte *b = (const byte *)~buf;
			int fmt = b[0] >> 6;
			int csid = b[0] & 0x3F;
			pos = 1;
			if(csid == 0) { if(avail < 2) return false; csid = b[1] + 64; pos = 2; }
			else if(csid == 1) { if(avail < 3) return false; csid = (b[2] << 8) + b[1] + 64; pos = 3; }
			Stream& st = streams.GetAdd(csid);
			static const int hlen[4] = { 11, 7, 3, 0 };
			if(avail < pos + hlen[fmt]) return false;
			uint32 ts = st.ts_field;
			int len = st.len, type = st.type;
			uint32 sid = st.stream_id;
			int hp = pos;
			if(fmt <= 2) {
				ts = (b[hp] << 16) | (b[hp + 1] << 8) | b[hp + 2];
				hp += 3;
				if(fmt <= 1) {
					len = (b[hp] << 16) | (b[hp + 1] << 8) | b[hp + 2];
					type = b[hp + 3];
					hp += 4;
				}
				if(fmt == 0) {
					sid = b[hp] | (b[hp + 1] << 8) | (b[hp + 2] << 16) | ((uint32)b[hp + 3] << 24);
					hp += 4;
				}
			}
			bool has_ext = (fmt <= 2 ? ts == 0xFFFFFF : st.ext);
			uint32 ext_ts = 0;
			if(has_ext) {
				if(avail < hp + 4) return false;
				ext_ts = ((uint32)b[hp] << 24) | (b[hp + 1] << 16) | (b[hp + 2] << 8) | b[hp + 3];
				hp += 4;
			}
			int have = st.payload.GetCount();
			int need = len - have;
			int n = min(chunk_size, need);
			if(len == 0) n = 0;
			if(avail < hp + n) return false;
			// commit header state
			if(fmt <= 2) {
				st.ts_field = ts;
				st.ext = (ts == 0xFFFFFF);
				uint32 val = has_ext ? ext_ts : ts;
				if(fmt == 0) st.abs_ts = val;
				else st.abs_ts += val;       // fmt 1/2 carry a delta
				st.delta = val;
			}
			else if(have == 0)
				st.abs_ts += st.delta;       // fmt 3 starting a new message re-applies the last delta
			if(fmt <= 1) { st.len = len; st.type = type; }
			if(fmt == 0) st.stream_id = sid;
			st.payload.Cat((const char *)b + hp, n);
			buf.Remove(0, hp + n);
			if(st.payload.GetCount() >= st.len) {
				m.type = st.type;
				m.ts = st.abs_ts;
				m.stream_id = st.stream_id;
				m.payload = st.payload;
				st.payload.Clear();
				return true;
			}
		}
	}
private:
	struct Stream {
		uint32 ts_field = 0, abs_ts = 0, delta = 0, stream_id = 0;
		int len = 0, type = 0;
		bool ext = false;
		String payload;
	};
	int chunk_size = 128;
	String buf;
	ArrayMap<int, Stream> streams;
};

// ===========================================================================
// FLV
struct FlvTag {
	int    type = 0;       // 8 audio, 9 video, 18 script
	uint32 ts = 0;
	String data;
	bool   key = false;    // video key frame
	bool   seq = false;    // AVC sequence header
};

String FlvHeader(bool video, bool audio)
{
	String h("FLV", 3);
	h.Cat(1);
	h.Cat((video ? 1 : 0) | (audio ? 4 : 0));
	h.Cat(0); h.Cat(0); h.Cat(0); h.Cat(9);
	h.Cat(0); h.Cat(0); h.Cat(0); h.Cat(0);     // PreviousTagSize0
	return h;
}

String FlvEncodeTag(const FlvTag& t)
{
	String o;
	int n = t.data.GetCount();
	o.Cat((char)t.type);
	o.Cat((char)(n >> 16)); o.Cat((char)(n >> 8)); o.Cat((char)n);
	o.Cat((char)(t.ts >> 16)); o.Cat((char)(t.ts >> 8)); o.Cat((char)t.ts); o.Cat((char)(t.ts >> 24));
	o.Cat(0); o.Cat(0); o.Cat(0);
	o.Cat(t.data);
	uint32 prev = 11 + n;
	o.Cat((char)(prev >> 24)); o.Cat((char)(prev >> 16)); o.Cat((char)(prev >> 8)); o.Cat((char)prev);
	return o;
}

// Incremental FLV demuxer (ffmpeg's stdout).
class FlvParser {
public:
	void Feed(const void *d, int n) { buf.Cat((const char *)d, n); }
	bool Next(FlvTag& t)
	{
		if(!header_done) {
			if(buf.GetCount() < 13) return false;
			if(memcmp(~buf, "FLV", 3) != 0) { bad = true; return false; }
			int off = ((byte)buf[5] << 24) | ((byte)buf[6] << 16) | ((byte)buf[7] << 8) | (byte)buf[8];
			if(buf.GetCount() < off + 4) return false;
			buf.Remove(0, off + 4);
			header_done = true;
		}
		if(buf.GetCount() < 11) return false;
		const byte *b = (const byte *)~buf;
		int n = (b[1] << 16) | (b[2] << 8) | b[3];
		if(buf.GetCount() < 11 + n + 4) return false;
		t.type = b[0] & 0x1F;
		t.ts = (b[4] << 16) | (b[5] << 8) | b[6] | ((uint32)b[7] << 24);
		t.data = String((const char *)b + 11, n);
		t.key = t.seq = false;
		if(t.type == 9 && n >= 2) {
			int ft = (byte)t.data[0] >> 4, codec = (byte)t.data[0] & 15;
			if(codec == 7) {
				int pt = (byte)t.data[1];
				t.seq = pt == 0;
				t.key = ft == 1 && pt == 1;
			}
		}
		buf.Remove(0, 11 + n + 4);
		return true;
	}
	bool bad = false;
private:
	String buf;
	bool header_done = false;
};

// Fan-out of FLV tags with a bounded queue per client.
struct FlvSub {
	Mutex m;
	ConditionVariable cv;
	std::deque<FlvTag> q;
	bool need_key = false;
	bool closed = false;
	int64 dropped = 0;
	int64 resyncs = 0;
	bool started = false;      // initial header/GOP delivered
};

class FlvHub {
public:
	int max_queue = 250;

	void Publish(const FlvTag& t, Atomic& resync_counter, Atomic& drop_counter)
	{
		Mutex::Lock __(mu);
		if(t.type == 18) {
			meta = t;
			have_meta = true;
		}
		else if(t.type == 9 && t.seq) {
			vseq = t;
			have_vseq = true;
		}
		else if(t.type == 9 && t.key) {
			gop.clear();
			gop.push_back(t);
		}
		else if(t.type == 9 || t.type == 8) {
			if(!gop.empty()) gop.push_back(t);
			if(gop.size() > 4000) gop.clear();
		}
		for(int i = 0; i < subs.GetCount(); i++) {
			FlvSub& s = *subs[i];
			Mutex::Lock l(s.m);
			if(s.closed) continue;
			if((int)s.q.size() >= max_queue) {      // slow client: drop everything queued, wait for the next key frame
				drop_counter += (int)s.q.size();
				s.dropped += (int64)s.q.size();
				s.q.clear();
				s.need_key = true;
				s.resyncs++;
				resync_counter++;
			}
			if(s.need_key) {
				if(t.type != 9 || !t.key) continue;
				s.need_key = false;
				if(have_vseq) s.q.push_back(vseq);   // decoder config again so that a resync is self-contained
			}
			if(t.type == 9 && t.seq && s.started) continue;   // already delivered at subscribe time
			s.q.push_back(t);
			s.cv.Signal();
		}
	}

	// Registers a client and preloads: metadata, sequence header, current GOP (so playback starts at once).
	bool Subscribe(FlvSub *s)
	{
		Mutex::Lock __(mu);
		if(!have_vseq) return false;
		Mutex::Lock l(s->m);
		if(have_meta) s->q.push_back(meta);
		s->q.push_back(vseq);
		for(size_t i = 0; i < gop.size(); i++) s->q.push_back(gop[i]);
		s->started = true;
		subs.Add(s);
		return true;
	}

	void Unsubscribe(FlvSub *s)
	{
		Mutex::Lock __(mu);
		for(int i = 0; i < subs.GetCount(); i++)
			if(subs[i] == s) { subs.Remove(i); break; }
	}

	void CloseAll()
	{
		Mutex::Lock __(mu);
		for(int i = 0; i < subs.GetCount(); i++) {
			Mutex::Lock l(subs[i]->m);
			subs[i]->closed = true;
			subs[i]->cv.Broadcast();
		}
	}

	bool Ready() { Mutex::Lock __(mu); return have_vseq; }
	int Count() { Mutex::Lock __(mu); return subs.GetCount(); }

private:
	Mutex mu;
	Vector<FlvSub *> subs;
	FlvTag meta, vseq;
	bool have_meta = false, have_vseq = false;
	std::deque<FlvTag> gop;
};

// Latest-frame-wins JPEG fan-out (MJPEG never queues: a slow viewer just sees fewer frames).
class JpegHub {
public:
	void Publish(const String& jpg)
	{
		Mutex::Lock __(mu);
		latest = jpg;
		seq++;
		cv.Broadcast();
	}
	bool Wait(uint64& cursor, String& out, int timeout_ms)
	{
		Mutex::Lock __(mu);
		if(seq <= cursor) cv.Wait(mu, timeout_ms);
		if(seq <= cursor) return false;
		out = latest;
		cursor = seq;
		return true;
	}
	bool Latest(String& out) { Mutex::Lock __(mu); if(seq == 0) return false; out = latest; return true; }
	uint64 Seq() { Mutex::Lock __(mu); return seq; }
	void Wake() { Mutex::Lock __(mu); cv.Broadcast(); }
private:
	Mutex mu;
	ConditionVariable cv;
	String latest;
	uint64 seq = 0;
};

} // namespace

// ===========================================================================
typedef std::atomic<int64_t> A64;

struct LiveStreamServer::Impl {
	LiveStreamConfig cfg;
	FrameRetentionRing *ring = nullptr;
	volatile bool running = false;
	String err;
	int64 start_ms = 0;

	// encoder process
	pid_t ffpid = -1;
	int in_fd = -1, flv_fd = -1, mj_fd = -1;
	String log_path;

	FlvHub flv;
	JpegHub jpg;
	LiveControlFn control;
	int rtmp_lfd = -1, http_lfd = -1;
	Thread feeder, flv_reader, mj_reader, rtmp_acc, http_acc;

	struct Client {
		Thread th;
		std::atomic<bool> done{false};
		int fd = -1;
	};
	Mutex cmu;
	Array<Client> clients;

	A64 frames_fed{0}, skipped{0}, bad{0}, vtags{0}, flv_bytes{0}, mj_frames{0};
	A64 n_rtmp{0}, n_http_flv{0}, n_mjpeg{0}, clients_total{0}, slow_disc{0};
	Atomic resyncs, dropped;
	Impl() { resyncs = 0; dropped = 0; }
	Mutex lat_mu;
	std::deque<int64> feed_times;
	double lat_sum = 0;
	int64 lat_n = 0, lat_max = 0, lat_last = 0;

	~Impl() { Shutdown(); }

	bool StartEncoder();
	void Shutdown();
	void FeederLoop();
	void FlvReaderLoop();
	void MjpegReaderLoop();
	void AcceptLoop(int lfd, bool rtmp);
	void ReapClients();
	void RtmpClient(Client *c);
	void HttpClient(Client *c);
	void ServeFlv(int fd);
	void ServeMjpeg(int fd);
	void ServeFile(int fd, const String& name, const String& token);
	String StatusJson();
	LiveStreamStats Stats();
};

bool LiveStreamServer::Impl::StartEncoder()
{
	int inp[2], outp[2], mjp[2];
	if(pipe(inp) != 0 || pipe(outp) != 0 || pipe(mjp) != 0) {
		err = "pipe() failed";
		return false;
	}
	int W = cfg.width, H = cfg.height, F = cfg.fps, B = cfg.bitrate_kbps;
	String hlsd = cfg.hls_dir;
	Vector<String> a;
	a << cfg.ffmpeg << "-hide_banner" << "-nostats" << "-v" << "warning"
	  << "-f" << "rawvideo" << "-pixel_format" << "rgb24" << "-video_size" << (AsString(W) + "x" + AsString(H))
	  << "-framerate" << AsString(F) << "-use_wallclock_as_timestamps" << "1" << "-i" << "pipe:0" << "-an";
	if(cfg.flv || cfg.hls) {
		a << "-map" << "0:v" << "-fps_mode" << "cfr" << "-r" << AsString(F)
		  << "-c:v" << "libx264" << "-preset" << "ultrafast" << "-tune" << "zerolatency"
		  << "-profile:v" << "main" << "-pix_fmt" << "yuv420p"
		  << "-g" << AsString(F) << "-keyint_min" << AsString(F) << "-sc_threshold" << "0" << "-bf" << "0"
		  << "-b:v" << (AsString(B) + "k") << "-maxrate" << (AsString(B) + "k") << "-bufsize" << (AsString(B * 2) + "k")
		  << "-flags" << "+global_header";
		String hls = "[f=hls:hls_time=1:hls_list_size=6:hls_flags=delete_segments+omit_endlist+independent_segments:hls_segment_filename=" +
		             hlsd + "/seg%d.ts]" + hlsd + "/index.m3u8";
		if(cfg.flv && cfg.hls) a << "-f" << "tee" << ("[f=flv]pipe:1|" + hls);
		else if(cfg.flv) a << "-f" << "flv" << "-flush_packets" << "1" << "pipe:1";
		else a << "-f" << "hls" << "-hls_time" << "1" << "-hls_list_size" << "6" << "-hls_flags"
		       << "delete_segments+omit_endlist+independent_segments" << "-hls_segment_filename" << (hlsd + "/seg%d.ts") << (hlsd + "/index.m3u8");
	}
	if(cfg.mjpeg)
		a << "-map" << "0:v" << "-fps_mode" << "cfr" << "-r" << AsString(F) << "-c:v" << "mjpeg" << "-q:v" << "5"
		  << "-pix_fmt" << "yuvj420p" << "-strict" << "-1" << "-f" << "image2pipe" << "pipe:3";

	log_path = AppendFileName(cfg.hls_dir.IsEmpty() ? GetTempPath() : cfg.hls_dir, "ffmpeg.log");
	std::vector<std::string> store;
	for(int i = 0; i < a.GetCount(); i++) store.push_back(std::string(~a[i], a[i].GetCount()));
	std::vector<char *> argv;
	for(size_t i = 0; i < store.size(); i++) argv.push_back((char *)store[i].c_str());
	argv.push_back(nullptr);
	std::string logp(~log_path, log_path.GetCount());

	pid_t pid = fork();
	if(pid < 0) {
		err = "fork() failed";
		return false;
	}
	if(pid == 0) {
		dup2(inp[0], 0);
		dup2(outp[1], 1);
		dup2(mjp[1], 3);
		int lf = open(logp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if(lf >= 0) { dup2(lf, 2); }
		for(int fd = 4; fd < 256; fd++) close(fd);
		execvp(argv[0], argv.data());
		_exit(127);
	}
	ffpid = pid;
	close(inp[0]); close(outp[1]); close(mjp[1]);
	in_fd = inp[1];
	flv_fd = outp[0];
	mj_fd = mjp[0];
	fcntl(in_fd, F_SETFD, FD_CLOEXEC);
	fcntl(flv_fd, F_SETFD, FD_CLOEXEC);
	fcntl(mj_fd, F_SETFD, FD_CLOEXEC);
	return true;
}

void LiveStreamServer::Impl::FeederLoop()
{
	uint64 cursor = ring->GetLatestSeq();
	Vector<byte> rgb;
	while(running) {
		VsmFrame f;
		int64 sk = 0;
		if(!ring->WaitNext(cursor, f, 100, &sk))
			continue;
		skipped += sk;
		if(f.width != cfg.width || f.height != cfg.height || (f.channels != 3 && f.channels != 4) ||
		   f.data.GetCount() != f.width * f.height * f.channels) {
			bad++;
			continue;
		}
		const byte *src = f.data.Begin();
		int len = cfg.width * cfg.height * 3;
		if(f.channels == 4) {
			rgb.SetCount(len);
			const byte *s = f.data.Begin();
			byte *d = rgb.Begin();
			for(int i = 0; i < cfg.width * cfg.height; i++, s += 4, d += 3) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; }
			src = rgb.Begin();
		}
		int off = 0;
		bool fail = false;
		while(off < len && running) {
			ssize_t n = write(in_fd, src + off, len - off);
			if(n < 0) {
				if(errno == EINTR) continue;
				fail = true;
				break;
			}
			off += (int)n;
		}
		if(fail) {
			err = "encoder stopped accepting frames (ffmpeg exited); see " + log_path;
			running = false;
			break;
		}
		if(off == len) {
			Mutex::Lock __(lat_mu);
			feed_times.push_back(msecs());
			if(feed_times.size() > 200) feed_times.pop_front();
			frames_fed++;
		}
	}
}

void LiveStreamServer::Impl::FlvReaderLoop()
{
	FlvParser parser;
	byte buf[65536];
	while(running) {
		int n = PipeRead(flv_fd, buf, sizeof(buf), 200);
		if(n < 0) break;
		if(n == 0) continue;
		flv_bytes += n;
		parser.Feed(buf, n);
		FlvTag t;
		while(parser.Next(t)) {
			if(t.type == 9 && !t.seq) {
				vtags++;
				Mutex::Lock __(lat_mu);
				if(!feed_times.empty()) {
					int64 lat = msecs() - feed_times.front();
					feed_times.pop_front();
					lat_last = lat;
					lat_sum += (double)lat;
					lat_n++;
					if(lat > lat_max) lat_max = lat;
				}
			}
			flv.max_queue = cfg.max_client_queue;
			flv.Publish(t, resyncs, dropped);
		}
		if(parser.bad) break;
	}
}

void LiveStreamServer::Impl::MjpegReaderLoop()
{
	String acc;
	byte buf[65536];
	while(running) {
		int n = PipeRead(mj_fd, buf, sizeof(buf), 200);
		if(n < 0) break;
		if(n == 0) continue;
		acc.Cat((const char *)buf, n);
		for(;;) {     // extract complete JPEGs: SOI (FFD8) ... EOI (FFD9)
			const byte *b = (const byte *)~acc;
			int len = acc.GetCount();
			int s = -1;
			for(int i = 0; i + 1 < len; i++)
				if(b[i] == 0xFF && b[i + 1] == 0xD8) { s = i; break; }
			if(s < 0) { if(len > 1) acc.Remove(0, len - 1); break; }
			int e = -1;
			for(int i = s + 2; i + 1 < len; i++)
				if(b[i] == 0xFF && b[i + 1] == 0xD9) { e = i + 2; break; }
			if(e < 0) { if(s > 0) acc.Remove(0, s); break; }
			jpg.Publish(String((const char *)b + s, e - s));
			mj_frames++;
			acc.Remove(0, e);
		}
	}
}

void LiveStreamServer::Impl::ReapClients()
{
	Mutex::Lock __(cmu);
	for(int i = clients.GetCount() - 1; i >= 0; i--) {
		if(clients[i].done) {
			clients[i].th.Wait();
			clients.Remove(i);
		}
	}
}

void LiveStreamServer::Impl::AcceptLoop(int lfd, bool rtmp)
{
	while(running) {
		pollfd p;
		p.fd = lfd;
		p.events = POLLIN;
		p.revents = 0;
		int r = poll(&p, 1, 200);
		if(r <= 0) {
			ReapClients();
			continue;
		}
		int fd = accept(lfd, nullptr, nullptr);
		if(fd < 0) continue;
		int one = 1;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		if(cfg.client_sndbuf > 0) setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &cfg.client_sndbuf, sizeof(int));
		clients_total++;
		Mutex::Lock __(cmu);
		Client& c = clients.Add();
		c.fd = fd;
		Client *cp = &c;
		if(rtmp) c.th.Run([this, cp] { RtmpClient(cp); cp->done = true; });
		else c.th.Run([this, cp] { HttpClient(cp); cp->done = true; });
	}
}

// ---------------------------------------------------------------------------
// RTMP play-side server
void LiveStreamServer::Impl::RtmpClient(Client *c)
{
	int fd = c->fd;
	const int TO = cfg.send_timeout_ms;
	// --- handshake (simple): C0 C1 -> S0 S1 S2, C2
	byte c0;
	byte c1[1536];
	if(!SockRecvAll(fd, &c0, 1, 5000, &running) || c0 != 3 || !SockRecvAll(fd, c1, 1536, 5000, &running)) {
		SockClose(fd);
		return;
	}
	{
		String s;
		s.Cat(3);
		byte s1[1536];
		memset(s1, 0, sizeof(s1));
		for(int i = 8; i < 1536; i++) s1[i] = (byte)Random(256);
		s.Cat((const char *)s1, 1536);
		s.Cat((const char *)c1, 1536);                // S2 echoes C1
		if(SockSend(fd, s, TO) != 0) { SockClose(fd); return; }
	}
	byte c2[1536];
	if(!SockRecvAll(fd, c2, 1536, 5000, &running)) { SockClose(fd); return; }

	RtmpChunkDecoder dec;
	int out_chunk = 4096;
	bool playing = false, closed = false;
	String app_name;
	FlvSub sub;
	bool subscribed = false;
	int64 hs_deadline = msecs() + 10000;

	auto send_msg = [&](int csid, uint32 ts, int type, uint32 sid, const String& payload) -> bool {
		int r = SockSend(fd, RtmpEncodeMessage(csid, ts, type, sid, payload, out_chunk), TO);
		if(r == -2) slow_disc++;
		return r == 0;
	};
	auto be32 = [](uint32 v) { String s; s.Cat((char)(v >> 24)); s.Cat((char)(v >> 16)); s.Cat((char)(v >> 8)); s.Cat((char)v); return s; };
	auto status = [&](const String& level, const String& code, const String& desc, uint32 sid) -> bool {
		AmfWriter w;
		w.Str("onStatus"); w.Num(0); w.Null();
		w.ObjBegin(); w.PStr("level", level); w.PStr("code", code); w.PStr("description", desc); w.ObjEnd();
		return send_msg(3, 0, 20, sid, w.s);
	};

	auto handle = [&](const RtmpMessage& m) {
		if(m.type == 1 && m.payload.GetCount() >= 4) {
			const byte *p = (const byte *)~m.payload;
			dec.SetChunkSize((int)(((uint32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) & 0x7FFFFFFF));
			return;
		}
		if(m.type != 20) return;
		AmfReader r(m.payload);
		Value cmd, txn;
		if(!r.Read(cmd) || !r.Read(txn)) return;
		String name = cmd.ToString();
		double t = txn.Is<double>() ? (double)txn : 0;
		if(name == "connect") {
			Value obj;
			if(r.Read(obj) && obj.Is<ValueMap>()) app_name = ((ValueMap)obj)["app"].ToString();
			send_msg(2, 0, 5, 0, be32(5000000));                       // Window Acknowledgement Size
			String bw = be32(5000000); bw.Cat(2);
			send_msg(2, 0, 6, 0, bw);                                  // Set Peer Bandwidth (dynamic)
			String sb = String('\0', 2); sb.Cat(be32(0));
			send_msg(2, 0, 4, 0, sb);                                  // User Control: StreamBegin(0)
			send_msg(2, 0, 1, 0, be32(out_chunk));                     // Set Chunk Size
			AmfWriter w;
			w.Str("_result"); w.Num(t);
			w.ObjBegin(); w.PStr("fmsVer", "FMS/3,0,1,123"); w.PNum("capabilities", 31); w.ObjEnd();
			w.ObjBegin(); w.PStr("level", "status"); w.PStr("code", "NetConnection.Connect.Success");
			w.PStr("description", "Connection succeeded."); w.PNum("objectEncoding", 0); w.ObjEnd();
			send_msg(3, 0, 20, 0, w.s);
		}
		else if(name == "createStream") {
			AmfWriter w;
			w.Str("_result"); w.Num(t); w.Null(); w.Num(1);
			send_msg(3, 0, 20, 0, w.s);
		}
		else if(name == "getStreamLength" || name == "releaseStream" || name == "FCPublish" || name == "FCUnpublish") {
			AmfWriter w;
			w.Str("_result"); w.Num(t); w.Null(); w.Null();
			send_msg(3, 0, 20, 0, w.s);
		}
		else if(name == "publish") {
			status("error", "NetStream.Publish.BadName", "This server is play-only.", m.stream_id);
			closed = true;
		}
		else if(name == "play") {
			Value nul, sv;
			r.Read(nul);
			String sname = r.Read(sv) ? sv.ToString() : String();
			int q = sname.Find('?');
			if(q >= 0) sname = sname.Left(q);
			if(sname != cfg.stream || (!app_name.IsEmpty() && app_name != cfg.app)) {
				status("error", "NetStream.Play.StreamNotFound", "Stream not found: " + app_name + "/" + sname, m.stream_id);
				closed = true;
				return;
			}
			if(!flv.Subscribe(&sub)) {
				status("error", "NetStream.Play.Failed", "Stream is not ready.", m.stream_id);
				closed = true;
				return;
			}
			subscribed = true;
			String sb = String('\0', 2); sb.Cat(be32(1));
			send_msg(2, 0, 4, 0, sb);                                  // StreamBegin(1)
			status("status", "NetStream.Play.Reset", "Playing and resetting " + sname + ".", 1);
			status("status", "NetStream.Play.Start", "Started playing " + sname + ".", 1);
			AmfWriter d;
			d.Str("|RtmpSampleAccess"); d.Bool(true); d.Bool(true);
			send_msg(5, 0, 18, 1, d.s);
			playing = true;
			n_rtmp++;
		}
		else if(name == "deleteStream" || name == "closeStream") {
			closed = true;
		}
	};

	auto pump_input = [&](int wait_ms) -> bool {      // false = connection closed
		byte buf[4096];
		for(;;) {
			int n = SockRecv(fd, buf, sizeof(buf), wait_ms);
			if(n < 0) return false;
			if(n == 0) return true;
			dec.Feed(buf, n);
			RtmpMessage m;
			while(dec.Next(m)) handle(m);
			wait_ms = 0;
		}
	};

	while(running && !closed && !playing) {
		if(!pump_input(200) || msecs() > hs_deadline) { closed = true; break; }
	}
	while(running && !closed && playing) {
		FlvTag t;
		bool have = false;
		{
			Mutex::Lock l(sub.m);
			if(sub.q.empty() && !sub.closed) sub.cv.Wait(sub.m, 100);
			if(sub.closed) break;
			if(!sub.q.empty()) {
				t = sub.q.front();
				sub.q.pop_front();
				have = true;
			}
		}
		if(have) {
			int csid = t.type == 9 ? 6 : t.type == 8 ? 4 : 5;
			if(!send_msg(csid, t.ts, t.type, 1, t.data)) break;
		}
		if(!pump_input(0)) break;
	}
	if(subscribed) flv.Unsubscribe(&sub);
	if(playing) n_rtmp--;
	SockClose(fd);
}

// ---------------------------------------------------------------------------
// HTTP: FLV, MJPEG, HLS, snapshot, status, demo page
static String HttpHeader(int code, const char *reason, const char *ctype, int64 len = -1, bool keepalive = false)
{
	String h;
	h << "HTTP/1.1 " << code << " " << reason << "\r\nContent-Type: " << ctype
	  << "\r\nCache-Control: no-cache, no-store\r\nAccess-Control-Allow-Origin: *\r\n";
	if(len >= 0) h << "Content-Length: " << len << "\r\n";
	h << (keepalive ? "Connection: keep-alive" : "Connection: close") << "\r\n\r\n";
	return h;
}

void LiveStreamServer::Impl::ServeFlv(int fd)
{
	FlvSub sub;
	int64 limit = msecs() + 8000;
	while(running && !flv.Subscribe(&sub)) {
		if(msecs() > limit) {
			String b = "stream not ready\n";
			SockSend(fd, HttpHeader(503, "Service Unavailable", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
			return;
		}
		Sleep(50);
	}
	if(!running) return;
	n_http_flv++;
	String head = HttpHeader(200, "OK", "video/x-flv") + FlvHeader(true, false);
	int r = SockSend(fd, head, cfg.send_timeout_ms);
	while(r == 0 && running) {
		FlvTag t;
		bool have = false;
		{
			Mutex::Lock l(sub.m);
			if(sub.q.empty() && !sub.closed) sub.cv.Wait(sub.m, 100);
			if(sub.closed) break;
			if(!sub.q.empty()) { t = sub.q.front(); sub.q.pop_front(); have = true; }
		}
		if(have) r = SockSend(fd, FlvEncodeTag(t), cfg.send_timeout_ms);
		else {   // detect a client that went away while idle
			byte b[16];
			if(SockRecv(fd, b, sizeof(b), 0) < 0) break;
		}
	}
	if(r == -2) slow_disc++;
	flv.Unsubscribe(&sub);
	n_http_flv--;
}

void LiveStreamServer::Impl::ServeMjpeg(int fd)
{
	n_mjpeg++;
	int r = SockSend(fd, HttpHeader(200, "OK", "multipart/x-mixed-replace; boundary=frame"), cfg.send_timeout_ms);
	uint64 cursor = 0;
	String j;
	while(r == 0 && running) {
		if(jpg.Wait(cursor, j, 300)) {
			String part;
			part << "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " << j.GetCount() << "\r\n\r\n";
			r = SockSend(fd, part, cfg.send_timeout_ms);
			if(r == 0) r = SockSend(fd, j, cfg.send_timeout_ms);
			if(r == 0) r = SockSend(fd, "\r\n", 2, cfg.send_timeout_ms);
		}
		else {
			byte b[16];
			if(SockRecv(fd, b, sizeof(b), 0) < 0) break;
		}
	}
	if(r == -2) slow_disc++;
	n_mjpeg--;
}

void LiveStreamServer::Impl::ServeFile(int fd, const String& name, const String& token)
{
	bool ok = name.GetCount() > 0 && name.GetCount() < 64;
	for(int i = 0; ok && i < name.GetCount(); i++) {
		int ch = name[i];
		ok = IsAlNum(ch) || ch == '.' || ch == '_' || ch == '-';
	}
	if(ok && name.Find("..") >= 0) ok = false;
	String path = AppendFileName(cfg.hls_dir, name);
	if(!ok || !FileExists(path)) {
		String b = "not found\n";
		SockSend(fd, HttpHeader(404, "Not Found", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
		return;
	}
	String data = LoadFile(path);
	if(!token.IsEmpty() && name.EndsWith(".m3u8")) {      // segment requests must carry the token too
		String out;
		Vector<String> lines = Split(data, '\n', false);
		for(const String& l : lines) {
			out << l;
			if(!l.IsEmpty() && l[0] != '#') out << "?t=" << token;
			out << "\n";
		}
		data = out;
	}
	const char *ct = name.EndsWith(".m3u8") ? "application/vnd.apple.mpegurl" : name.EndsWith(".ts") ? "video/mp2t" : "application/octet-stream";
	SockSend(fd, HttpHeader(200, "OK", ct, data.GetCount()) + data, cfg.send_timeout_ms);
}

void LiveStreamServer::Impl::HttpClient(Client *c)
{
	int fd = c->fd;
	String req;
	int64 deadline = msecs() + 3000;
	while(running && req.GetCount() < 8192 && req.Find("\r\n\r\n") < 0 && msecs() < deadline) {
		char b[1024];
		int n = SockRecv(fd, b, sizeof(b), 200);
		if(n < 0) { SockClose(fd); return; }
		if(n > 0) req.Cat(b, n);
	}
	int sp1 = req.Find(' ');
	int sp2 = sp1 >= 0 ? req.Find(' ', sp1 + 1) : -1;
	if(sp1 < 0 || sp2 < 0) { SockClose(fd); return; }
	String method = req.Left(sp1);
	String path = req.Mid(sp1 + 1, sp2 - sp1 - 1);
	int q = path.Find('?');
	if(q >= 0) path = path.Left(q);
	String base = "/" + cfg.app + "/" + cfg.stream;
	VectorMap<String, String> args;
	if(q >= 0) {
		Vector<String> kv = Split(req.Mid(sp1 + 1, sp2 - sp1 - 1).Mid(q + 1), '&');
		for(const String& p : kv) {
			int eq = p.Find('=');
			if(eq >= 0) args.GetAdd(UrlDecode(p.Left(eq))) = UrlDecode(p.Mid(eq + 1));
			else args.GetAdd(UrlDecode(p)) = "";
		}
	}
	bool authorized = cfg.token_secret.IsEmpty() ||
	                  CheckLiveToken(cfg.token_secret, cfg.app, cfg.stream, args.Get("t", String()), (int64)time(nullptr));
	if(method == "OPTIONS") {
		SockSend(fd, HttpHeader(204, "No Content", "text/plain", 0), cfg.send_timeout_ms);
	}
	else if(!authorized) {
		String b = "token required\n";
		SockSend(fd, HttpHeader(401, "Unauthorized", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
	}
	else if(method != "GET" && method != "HEAD" && method != "POST") {
		String b = "method not allowed\n";
		SockSend(fd, HttpHeader(405, "Method Not Allowed", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
	}
	else if(path == base + ".flv" && cfg.flv) ServeFlv(fd);
	else if(path == base + ".mjpeg" && cfg.mjpeg) ServeMjpeg(fd);
	else if(path == base + ".jpg" && cfg.mjpeg) {
		String j;
		if(jpg.Latest(j)) SockSend(fd, HttpHeader(200, "OK", "image/jpeg", j.GetCount()) + j, cfg.send_timeout_ms);
		else {
			String b = "no frame yet\n";
			SockSend(fd, HttpHeader(503, "Service Unavailable", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
		}
	}
	else if(path == "/" + cfg.app + "/control") {
		String j;
		if(!control) {
			String b = "no control handler\n";
			SockSend(fd, HttpHeader(404, "Not Found", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
		}
		else {
			j = control(args.Get("cmd", String()), args);
			SockSend(fd, HttpHeader(200, "OK", "application/json", j.GetCount()) + j, cfg.send_timeout_ms);
		}
	}
	else if(cfg.hls && path.StartsWith(base + "/")) ServeFile(fd, path.Mid(base.GetCount() + 1), cfg.token_secret.IsEmpty() ? String() : args.Get("t", String()));
	else if(path == "/" + cfg.app + "/status" || path == "/status") {
		String j = StatusJson();
		SockSend(fd, HttpHeader(200, "OK", "application/json", j.GetCount()) + j, cfg.send_timeout_ms);
	}
	else if(path == "/" || path == base + ".html") {
		String page;
		page << "<!doctype html><meta charset=utf-8><title>" << cfg.stream << " live</title>"
		     << "<style>body{font-family:sans-serif;background:#111;color:#ddd;margin:16px}img,video{max-width:100%;background:#000}</style>"
		     << "<h1>" << cfg.app << "/" << cfg.stream << "</h1>"
		     << "<h3>MJPEG (any browser)</h3><img src=\"" << base << ".mjpeg\">"
		     << "<h3>HLS (Safari/hls.js)</h3><video controls muted autoplay src=\"" << base << "/index.m3u8\"></video>"
		     << "<h3>Players</h3><pre>rtmp://HOST:" << cfg.rtmp_port << base << "\nhttp://HOST:" << cfg.http_port << base
		     << ".flv   (flv.js / mpv / VLC)\nhttp://HOST:" << cfg.http_port << base << "/index.m3u8   (hls.js / video.js)\n"
		     << "http://HOST:" << cfg.http_port << "/status   (JSON metrics)</pre>";
		SockSend(fd, HttpHeader(200, "OK", "text/html; charset=utf-8", page.GetCount()) + page, cfg.send_timeout_ms);
	}
	else {
		String b = "not found\n";
		SockSend(fd, HttpHeader(404, "Not Found", "text/plain", b.GetCount()) + b, cfg.send_timeout_ms);
	}
	SockClose(fd);
}

// ---------------------------------------------------------------------------
LiveStreamStats LiveStreamServer::Impl::Stats()
{
	LiveStreamStats s;
	s.running = running;
	s.uptime_ms = start_ms ? msecs() - start_ms : 0;
	s.frames_fed = frames_fed;
	s.frames_skipped_ring = skipped;
	s.frames_bad = bad;
	s.flv_video_tags = vtags;
	s.flv_bytes = flv_bytes;
	s.mjpeg_frames = mj_frames;
	s.rtmp_clients = (int)n_rtmp;
	s.http_flv_clients = (int)n_http_flv;
	s.mjpeg_clients = (int)n_mjpeg;
	s.clients_total = clients_total;
	s.slow_resyncs = (int)resyncs;
	s.tags_dropped = (int)dropped;
	s.slow_disconnects = slow_disc;
	{
		Mutex::Lock __(lat_mu);
		s.encode_latency_avg_ms = lat_n ? lat_sum / (double)lat_n : 0;
		s.encode_latency_max_ms = lat_max;
		s.encode_latency_last_ms = lat_last;
	}
	if(ring) s.ring = ring->GetStats();
	if(cfg.hls && !cfg.hls_dir.IsEmpty()) {
		FindFile ff(AppendFileName(cfg.hls_dir, "seg*.ts"));
		int n = 0;
		while(ff) { n++; ff.Next(); }
		s.hls_segments = n;
	}
	return s;
}

String LiveStreamServer::Impl::StatusJson() { return Stats().ToJson(); }

void LiveStreamServer::Impl::Shutdown()
{
	running = false;
	flv.CloseAll();
	jpg.Wake();
	{
		Mutex::Lock __(cmu);
		for(int i = 0; i < clients.GetCount(); i++)
			if(clients[i].fd >= 0) shutdown(clients[i].fd, SHUT_RDWR);
	}
	if(in_fd >= 0) { close(in_fd); in_fd = -1; }
	if(ffpid > 0) {
		for(int i = 0; i < 30; i++) {
			int st;
			if(waitpid(ffpid, &st, WNOHANG) == ffpid) { ffpid = -1; break; }
			Sleep(50);
			if(i == 10) kill(ffpid, SIGTERM);
		}
		if(ffpid > 0) {
			kill(ffpid, SIGKILL);
			int st;
			waitpid(ffpid, &st, 0);
			ffpid = -1;
		}
	}
	feeder.Wait();
	flv_reader.Wait();
	mj_reader.Wait();
	rtmp_acc.Wait();
	http_acc.Wait();
	{
		Mutex::Lock __(cmu);
		for(int i = 0; i < clients.GetCount(); i++) clients[i].th.Wait();
		clients.Clear();
	}
	SockClose(rtmp_lfd);
	SockClose(http_lfd);
	if(flv_fd >= 0) { close(flv_fd); flv_fd = -1; }
	if(mj_fd >= 0) { close(mj_fd); mj_fd = -1; }
}

#endif // PLATFORM_POSIX

String LiveStreamStats::ToJson() const
{
	String j;
	j << "{\"running\":" << (running ? "true" : "false")
	  << ",\"uptime_ms\":" << uptime_ms
	  << ",\"frames_fed\":" << frames_fed
	  << ",\"frames_skipped_ring\":" << frames_skipped_ring
	  << ",\"frames_bad\":" << frames_bad
	  << ",\"flv_video_tags\":" << flv_video_tags
	  << ",\"flv_bytes\":" << flv_bytes
	  << ",\"mjpeg_frames\":" << mjpeg_frames
	  << ",\"hls_segments\":" << hls_segments
	  << ",\"clients\":{\"rtmp\":" << rtmp_clients << ",\"http_flv\":" << http_flv_clients << ",\"mjpeg\":" << mjpeg_clients
	  << ",\"total\":" << clients_total << "}"
	  << ",\"slow_resyncs\":" << slow_resyncs
	  << ",\"tags_dropped\":" << tags_dropped
	  << ",\"slow_disconnects\":" << slow_disconnects
	  << ",\"encode_latency_ms\":{\"avg\":" << Format("%.1f", encode_latency_avg_ms) << ",\"last\":" << encode_latency_last_ms
	  << ",\"max\":" << encode_latency_max_ms << "}"
	  << ",\"ring\":{\"capacity\":" << ring.capacity << ",\"count\":" << ring.count << ",\"pushed\":" << ring.pushed
	  << ",\"evicted\":" << ring.evicted << ",\"evicted_unread\":" << ring.evicted_unread << ",\"rejected\":" << ring.rejected
	  << ",\"reader_skipped\":" << ring.reader_skipped << ",\"push_fps\":" << Format("%.1f", ring.push_fps)
	  << ",\"latest_age_ms\":" << ring.latest_age_ms << ",\"avg_read_latency_ms\":" << Format("%.1f", ring.avg_read_latency_ms)
	  << ",\"max_read_latency_ms\":" << ring.max_read_latency_ms << "}}";
	return j;
}

// ---------------------------------------------------------------------------
// Access tokens
static String HmacSha256Hex(const String& key_in, const String& msg)
{
	byte k[64];
	memset(k, 0, sizeof(k));
	if(key_in.GetCount() > 64) SHA256(k, key_in);
	else memcpy(k, ~key_in, key_in.GetCount());
	String ipad, opad;
	for(int i = 0; i < 64; i++) { ipad.Cat((char)(k[i] ^ 0x36)); opad.Cat((char)(k[i] ^ 0x5C)); }
	byte inner[32], outer[32];
	SHA256(inner, ipad + msg);
	SHA256(outer, opad + String((const char *)inner, 32));
	return HexString(String((const char *)outer, 32));
}

String MakeLiveToken(const String& secret, const String& app, const String& stream, int64 expiry_unix)
{
	String e = AsString(expiry_unix);
	return e + "." + HmacSha256Hex(secret, "videofeed:" + app + "/" + stream + ":" + e);
}

bool CheckLiveToken(const String& secret, const String& app, const String& stream, const String& token, int64 now_unix)
{
	int dot = token.Find('.');
	if(dot <= 0) return false;
	String e = token.Left(dot);
	for(int i = 0; i < e.GetCount(); i++)
		if(!IsDigit(e[i])) return false;
	if(e.GetCount() > 12 || ScanInt64(e) < now_unix) return false;
	String want = HmacSha256Hex(secret, "videofeed:" + app + "/" + stream + ":" + e);
	String have = token.Mid(dot + 1);
	if(have.GetCount() != want.GetCount()) return false;
	int diff = 0;
	for(int i = 0; i < want.GetCount(); i++) diff |= want[i] ^ have[i];     // constant-time compare
	return diff == 0;
}

#ifdef PLATFORM_POSIX
// ---------------------------------------------------------------------------
// Public API
LiveStreamServer::LiveStreamServer() {}
LiveStreamServer::~LiveStreamServer() { Stop(); }

bool LiveStreamServer::Start(FrameRetentionRing& ring, const LiveStreamConfig& cfg)
{
	LiveControlFn keep_control = impl_ ? impl_->control : LiveControlFn();
	Stop();
	signal(SIGPIPE, SIG_IGN);
	impl_.Create();
	Impl& d = *impl_;
	d.control = keep_control;
	d.cfg = cfg;
	d.ring = &ring;
	d.cfg.width &= ~1;      // yuv420p needs even dimensions
	d.cfg.height &= ~1;
	if(d.cfg.width < 16 || d.cfg.height < 16 || d.cfg.fps < 1 || d.cfg.fps > 120) {
		d.err = "invalid stream geometry / fps";
		return false;
	}
	if(!d.cfg.flv && !d.cfg.mjpeg && !d.cfg.hls) {
		d.err = "no output enabled";
		return false;
	}
	if(!d.cfg.flv && d.cfg.rtmp_port) d.cfg.rtmp_port = 0;
	if(system((d.cfg.ffmpeg + " -version >/dev/null 2>&1").Begin()) != 0) {
		d.err = "ffmpeg not found (needed as video encoder)";
		return false;
	}
	if(d.cfg.hls) {
		if(d.cfg.hls_dir.IsEmpty())
			d.cfg.hls_dir = AppendFileName(GetTempPath(), "vsm-live-" + AsString((int)getpid()) + "-" + AsString((int)msecs() & 0xFFFF));
		RealizeDirectory(d.cfg.hls_dir);
		FindFile ff(AppendFileName(d.cfg.hls_dir, "*"));
		while(ff) { if(ff.IsFile()) FileDelete(ff.GetPath()); ff.Next(); }
	}
	else if(d.cfg.hls_dir.IsEmpty())
		d.cfg.hls_dir = GetTempPath();
	if(d.cfg.rtmp_port > 0) {
		d.rtmp_lfd = SockListen(d.cfg.rtmp_port, d.cfg.bind_ip);
		if(d.rtmp_lfd < 0) { d.err = "cannot listen on RTMP port " + AsString(d.cfg.rtmp_port); impl_.Clear(); return false; }
	}
	if(d.cfg.http_port > 0) {
		d.http_lfd = SockListen(d.cfg.http_port, d.cfg.bind_ip);
		if(d.http_lfd < 0) { d.err = "cannot listen on HTTP port " + AsString(d.cfg.http_port); String e = d.err; impl_.Create(); impl_->err = e; return false; }
	}
	if(!d.StartEncoder()) {
		String e = d.err;
		impl_.Create();
		impl_->err = e;
		return false;
	}
	d.running = true;
	d.start_ms = msecs();
	d.flv.max_queue = d.cfg.max_client_queue;
	Impl *p = &d;
	d.feeder.Run([p] { p->FeederLoop(); });
	if(d.cfg.flv) d.flv_reader.Run([p] { p->FlvReaderLoop(); });
	if(d.cfg.mjpeg) d.mj_reader.Run([p] { p->MjpegReaderLoop(); });
	if(d.rtmp_lfd >= 0) { int fd = d.rtmp_lfd; d.rtmp_acc.Run([p, fd] { p->AcceptLoop(fd, true); }); }
	if(d.http_lfd >= 0) { int fd = d.http_lfd; d.http_acc.Run([p, fd] { p->AcceptLoop(fd, false); }); }
	return true;
}

void LiveStreamServer::SetControlHandler(LiveControlFn fn)
{
	if(!impl_) impl_.Create();
	impl_->control = fn;
}

void LiveStreamServer::Stop()
{
	if(impl_) {
		impl_->Shutdown();
	}
}

bool LiveStreamServer::IsRunning() const { return impl_ && impl_->running; }
String LiveStreamServer::GetLastError() const { return impl_ ? impl_->err : String(); }

bool LiveStreamServer::WaitReady(int timeout_ms)
{
	int64 end = msecs() + timeout_ms;
	while(impl_ && impl_->running && msecs() < end) {
		if(impl_->cfg.flv ? impl_->flv.Ready() : (impl_->cfg.mjpeg ? impl_->jpg.Seq() > 0 : impl_->Stats().hls_segments > 0))
			return true;
		Sleep(20);
	}
	return false;
}

LiveStreamStats LiveStreamServer::GetStats() const
{
	if(!impl_) return LiveStreamStats();
	return const_cast<Impl&>(*impl_).Stats();
}

String LiveStreamServer::GetRtmpUrl(const String& host) const
{
	return impl_ && impl_->cfg.rtmp_port ? "rtmp://" + host + ":" + AsString(impl_->cfg.rtmp_port) + "/" + impl_->cfg.app + "/" + impl_->cfg.stream : String();
}
String LiveStreamServer::GetHttpFlvUrl(const String& host) const
{
	return impl_ && impl_->cfg.http_port ? "http://" + host + ":" + AsString(impl_->cfg.http_port) + "/" + impl_->cfg.app + "/" + impl_->cfg.stream + ".flv" : String();
}
String LiveStreamServer::GetMjpegUrl(const String& host) const
{
	return impl_ && impl_->cfg.http_port ? "http://" + host + ":" + AsString(impl_->cfg.http_port) + "/" + impl_->cfg.app + "/" + impl_->cfg.stream + ".mjpeg" : String();
}
String LiveStreamServer::GetHlsUrl(const String& host) const
{
	return impl_ && impl_->cfg.http_port ? "http://" + host + ":" + AsString(impl_->cfg.http_port) + "/" + impl_->cfg.app + "/" + impl_->cfg.stream + "/index.m3u8" : String();
}
String LiveStreamServer::GetHlsDir() const { return impl_ ? impl_->cfg.hls_dir : String(); }

#else // PLATFORM_POSIX

struct LiveStreamServer::Impl {};

LiveStreamServer::LiveStreamServer() {}
LiveStreamServer::~LiveStreamServer() {}
void LiveStreamServer::SetControlHandler(LiveControlFn) {}
bool LiveStreamServer::Start(FrameRetentionRing&, const LiveStreamConfig&) { return false; }
void LiveStreamServer::Stop() {}
bool LiveStreamServer::IsRunning() const { return false; }
String LiveStreamServer::GetLastError() const { return "live streaming is supported on POSIX systems only"; }
bool LiveStreamServer::WaitReady(int) { return false; }
LiveStreamStats LiveStreamServer::GetStats() const { return LiveStreamStats(); }
String LiveStreamServer::GetRtmpUrl(const String&) const { return String(); }
String LiveStreamServer::GetHttpFlvUrl(const String&) const { return String(); }
String LiveStreamServer::GetMjpegUrl(const String&) const { return String(); }
String LiveStreamServer::GetHlsUrl(const String&) const { return String(); }
String LiveStreamServer::GetHlsDir() const { return String(); }

#endif // PLATFORM_POSIX

#ifdef PLATFORM_POSIX
// ===========================================================================
// Self-test: protocol unit tests, then live end-to-end tests with external players.
static String RunCmd(const String& cmd, int timeout_s, int *rc = nullptr)
{
	String full = "timeout " + AsString(timeout_s) + " bash -c " + VideoFfmpegPipe::ShellQuote(cmd) + " 2>&1";
	FILE *f = popen(full, "r");
	String out;
	if(!f) { if(rc) *rc = -1; return out; }
	char buf[1024];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0) out.Cat(buf, (int)n);
	int st = pclose(f);
	if(rc) *rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
	return out;
}

static int CountFramesVia(const String& url, int frames, int timeout_s, int *rc = nullptr)
{
	int r = 0;
	String out = RunCmd("ffmpeg -nostdin -v error -i " + VideoFfmpegPipe::ShellQuote(url) + " -frames:v " + AsString(frames) +
	                    " -f null - -progress pipe:1", timeout_s, &r);
	if(rc) *rc = r;
	int n = 0;
	Vector<String> lines = Split(out, '\n');
	for(int i = 0; i < lines.GetCount(); i++)
		if(lines[i].StartsWith("frame=")) n = StrInt(TrimBoth(lines[i].Mid(6)));
	return n;
}

static bool HaveTool(const char *name)
{
	return system((String("command -v ") + name + " >/dev/null 2>&1").Begin()) == 0;
}

bool LiveStreamServer::RunSelfTest(bool end_to_end)
{
	Cout() << "=== LiveStreamServer SelfTest (RTMP / HTTP-FLV / MJPEG / HLS) ===\n";
	int fails = 0;
	auto check = [&](const String& name, bool ok, const String& detail = String()) {
		Cout() << (ok ? "  [PASS] " : "  [FAIL] ") << name << (detail.IsEmpty() ? String() : "  -- " + detail) << "\n";
		Cout().Flush();
		if(!ok) fails++;
	};

	// ---------------- protocol unit tests ----------------
	Cout() << "[Live U1] AMF0 command encode/decode\n";
	{
		AmfWriter w;
		w.Str("connect"); w.Num(1);
		w.ObjBegin(); w.PStr("app", "live"); w.PStr("tcUrl", "rtmp://h/live"); w.PNum("fpad", 0); w.Key("flag"); w.Bool(true); w.ObjEnd();
		w.Null();
		AmfReader r(w.s);
		Value c, t, o, n;
		bool ok = r.Read(c) && r.Read(t) && r.Read(o) && r.Read(n) && r.AtEnd();
		check("connect command round trip", ok && c.ToString() == "connect" && (double)t == 1 && o.Is<ValueMap>() &&
		      ((ValueMap)o)["app"].ToString() == "live" && (bool)((ValueMap)o)["flag"] && n.IsNull());
		String trunc = w.s.Left(w.s.GetCount() / 2);
		AmfReader r2(trunc);
		Value a, b, c2;
		bool bad = !(r2.Read(a) && r2.Read(b) && r2.Read(c2));
		check("truncated AMF is rejected, not misparsed", bad);
	}

	Cout() << "[Live U2] RTMP chunk stream encode/decode\n";
	{
		bool all = true;
		String why;
		static const int sizes[] = { 0, 1, 100, 127, 128, 129, 300, 5000, 70000 };
		static const int chunks[] = { 128, 4096, 1 };
		for(int ci = 0; ci < 3 && all; ci++)
			for(int si = 0; si < 9 && all; si++) {
				if(chunks[ci] == 1 && sizes[si] > 300) continue;
				String payload;
				for(int i = 0; i < sizes[si]; i++) payload.Cat((char)(i * 31 + si));
				String wire = RtmpEncodeMessage(6, 1234, 9, 1, payload, chunks[ci]) +
				              RtmpEncodeMessage(6, 0x1000005, 9, 1, payload, chunks[ci]) +   // extended timestamp
				              RtmpEncodeMessage(3, 77, 20, 0, payload, chunks[ci]);
				RtmpChunkDecoder d;
				d.SetChunkSize(chunks[ci]);
				for(int i = 0; i < wire.GetCount(); i += 7)                                   // arbitrary TCP segmentation
					d.Feed(~wire + i, min(7, wire.GetCount() - i));
				RtmpMessage m1, m2, m3;
				bool g = d.Next(m1) && d.Next(m2) && d.Next(m3) && !d.Next(m1);
				if(!g || m1.payload != payload || m1.ts != 1234 || m1.type != 9 || m1.stream_id != 1 ||
				   m2.ts != 0x1000005 || m2.payload != payload || m3.ts != 77 || m3.type != 20 || m3.stream_id != 0 || m3.payload != payload) {
					all = false;
					why = "chunk " + AsString(chunks[ci]) + " size " + AsString(sizes[si]);
				}
			}
		check("fmt0/fmt3 messages, ext. timestamps, chunk sizes 1/128/4096, byte-wise feeding", all, why);
		// hand-made fmt1 / fmt2 / fmt3 header compression with timestamp deltas
		String w;
		auto b = [&](int v) { w.Cat((char)v); };
		b(0x06); b(0); b(0); b(100); b(0); b(0); b(3); b(9); b(1); b(0); b(0); b(0); b('a'); b('b'); b('c');   // fmt0 ts=100 len=3
		b(0x46); b(0); b(0); b(40); b(0); b(0); b(3); b(9); b('d'); b('e'); b('f');                              // fmt1 delta 40
		b(0x86); b(0); b(0); b(40); b('g'); b('h'); b('i');                                                      // fmt2 delta 40
		b(0xC6); b('j'); b('k'); b('l');                                                                         // fmt3: same delta again
		RtmpChunkDecoder d;
		d.Feed(~w, w.GetCount());
		RtmpMessage m;
		uint32 want[4] = { 100, 140, 180, 220 };
		const char *pl[4] = { "abc", "def", "ghi", "jkl" };
		bool ok = true;
		for(int i = 0; i < 4; i++)
			ok = ok && d.Next(m) && m.ts == want[i] && m.payload == pl[i] && m.type == 9 && m.stream_id == 1;
		check("fmt1 / fmt2 / fmt3 header compression with timestamp deltas", ok);
	}

	Cout() << "[Live U3] FLV demux and tag classification\n";
	{
		String flv = FlvHeader(true, false);
		FlvTag meta; meta.type = 18; meta.ts = 0; meta.data = "onMeta";
		FlvTag seq; seq.type = 9; seq.ts = 0; seq.data = String("\x17\x00\x00\x00\x00", 5) + "cfg";
		FlvTag key; key.type = 9; key.ts = 40; key.data = String("\x17\x01\x00\x00\x00", 5) + "IDR";
		FlvTag inter; inter.type = 9; inter.ts = 80; inter.data = String("\x27\x01\x00\x00\x00", 5) + "P";
		FlvTag big; big.type = 9; big.ts = 0x1000020; big.data = String("\x27\x01\x00\x00\x00", 5) + String('x', 70000);
		flv << FlvEncodeTag(meta) << FlvEncodeTag(seq) << FlvEncodeTag(key) << FlvEncodeTag(inter) << FlvEncodeTag(big);
		FlvParser p;
		for(int i = 0; i < flv.GetCount(); i += 13) p.Feed(~flv + i, min(13, flv.GetCount() - i));
		FlvTag t[5];
		bool ok = true;
		for(int i = 0; i < 5; i++) ok = ok && p.Next(t[i]);
		check("5 tags parsed from 13-byte slices", ok && !p.bad);
		check("classification: script / sequence header / key frame / inter frame",
		      ok && t[0].type == 18 && t[1].seq && !t[1].key && t[2].key && !t[2].seq && !t[3].key && !t[3].seq);
		check("timestamps incl. extended byte, payload sizes", ok && t[2].ts == 40 && t[4].ts == 0x1000020 && t[4].data.GetCount() == 70005);
		FlvParser bad;
		bad.Feed("NOTAFLVFILEATALL", 16);
		FlvTag x;
		check("garbage input is detected", !bad.Next(x) && bad.bad);
	}

	Cout() << "[Live U4] per-client queues: overflow drops to next key frame (slow client isolation)\n";
	{
		FlvHub hub;
		hub.max_queue = 6;
		Atomic rs, dr;
		rs = 0; dr = 0;
		FlvTag seq; seq.type = 9; seq.data = String("\x17\x00\x00\x00\x00", 5); seq.seq = true;
		FlvTag key; key.type = 9; key.data = String("\x17\x01\x00\x00\x00", 5); key.key = true;
		FlvTag p; p.type = 9; p.data = String("\x27\x01\x00\x00\x00", 5);
		hub.Publish(seq, rs, dr);
		FlvSub fast, slow;
		hub.Subscribe(&fast);
		hub.Subscribe(&slow);
		bool ok = fast.q.size() == 1 && fast.q.front().seq;      // late joiner gets the decoder config first
		for(int i = 0; i < 12; i++) {
			FlvTag k = (i % 5 == 0) ? key : p;
			k.ts = i * 40;
			hub.Publish(k, rs, dr);
			Mutex::Lock l(fast.m);
			if(!fast.q.empty() && i != 11) fast.q.clear();       // the fast client drains continuously
		}
		check("slow client is resynchronized, fast client unaffected",
		      slow.resyncs >= 1 && (int)rs >= 1 && (int)dr > 0 && fast.resyncs == 0 && ok);
		bool starts_on_key = true;
		{
			Mutex::Lock l(slow.m);
			starts_on_key = !slow.q.empty() && (slow.q.front().seq || slow.q.front().key);
			bool has_inter_before_key = false;
			if(slow.need_key) has_inter_before_key = true;
			if(slow.q.size() > 7) starts_on_key = false;
			check("after the resync the queue restarts from sequence header + key frame", starts_on_key && !has_inter_before_key);
		}
	}

	Cout() << "[Live U5] MJPEG hub keeps only the latest frame / test pattern\n";
	{
		JpegHub h;
		h.Publish("a"); h.Publish("b"); h.Publish("c");
		uint64 cur = 0;
		String o;
		check("latest wins, older frames are dropped", h.Wait(cur, o, 10) && o == "c" && !h.Wait(cur, o, 20));
		Vector<byte> f1, f2;
		RenderTestPatternFrame(320, 180, 10, 25, f1);
		RenderTestPatternFrame(320, 180, 11, 25, f2);
		Vector<byte> f1b;
		RenderTestPatternFrame(320, 180, 10, 25, f1b);
		check("test pattern frame: size, deterministic, changes every frame", f1.GetCount() == 320 * 180 * 3 && f1 == f1b && f1 != f2);
	}

	Cout() << "[Live U6] access tokens (HMAC-SHA256)\n";
	{
		check("HMAC-SHA256 matches RFC 4231 test case 2",
		      HmacSha256Hex("Jefe", "what do ya want for nothing?") == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
		int64 now = 1000000;
		String t = MakeLiveToken("s3cret", "live", "pattern", now + 60);
		check("valid token accepted", CheckLiveToken("s3cret", "live", "pattern", t, now));
		check("expired token refused", !CheckLiveToken("s3cret", "live", "pattern", t, now + 61));
		check("wrong secret / stream / app refused", !CheckLiveToken("other", "live", "pattern", t, now) &&
		      !CheckLiveToken("s3cret", "live", "other", t, now) && !CheckLiveToken("s3cret", "app2", "pattern", t, now));
		String tamper = t;
		tamper.Set(tamper.GetCount() - 1, tamper[tamper.GetCount() - 1] == '0' ? '1' : '0');
		check("tampered / malformed tokens refused", !CheckLiveToken("s3cret", "live", "pattern", tamper, now) &&
		      !CheckLiveToken("s3cret", "live", "pattern", "", now) && !CheckLiveToken("s3cret", "live", "pattern", "123.abc", now) &&
		      !CheckLiveToken("s3cret", "live", "pattern", "x.y", now) &&
		      !CheckLiveToken("s3cret", "live", "pattern", AsString(now + 60) + "." + String('a', 64), now));
		check("extending the expiry invalidates the token", !CheckLiveToken("s3cret", "live", "pattern", AsString(now + 9999) + t.Mid(t.Find('.')), now));
	}

	// ---------------- live end-to-end ----------------
	if(!end_to_end) {
		Cout() << (fails == 0 ? "All LiveStreamServer unit tests PASSED.\n" : "LiveStreamServer unit tests FAILED: " + AsString(fails) + " check(s)\n");
		return fails == 0;
	}
	if(!VideoFfmpegPipe::HasFfmpeg()) {
		check("ffmpeg available", false, "ffmpeg missing - live tests cannot run");
		return false;
	}
	Cout() << "[Live E] end-to-end: test pattern -> FrameRetentionRing -> live server -> external players\n";
	const int W = 640, H = 360, FPS = 25;
	int base = 30000 + (int)(getpid() % 20000);
	LiveStreamConfig cfg;
	cfg.width = W; cfg.height = H; cfg.fps = FPS;
	cfg.rtmp_port = base; cfg.http_port = base + 1;
	cfg.client_sndbuf = 8192;
	cfg.send_timeout_ms = 1500;
	cfg.max_client_queue = 60;
	FrameRetentionRing ring(120);
	LiveStreamServer srv;
	if(!srv.Start(ring, cfg)) {
		check("server start", false, srv.GetLastError());
		return false;
	}
	std::atomic<bool> produce{true};
	Thread prod;
	prod.Run([&] {
		uint32 n = 0;
		int64 t0 = msecs();
		Vector<byte> rgb;
		while(produce) {
			RenderTestPatternFrame(W, H, n, FPS, rgb);
			VsmFrame f;
			f.width = W; f.height = H; f.channels = 3;
			f.frame_id = n + 1;
			f.pts_ms = (int64)n * 1000 / FPS;
			f.data = pick(rgb);
			ring.PushSwap(f);
			rgb = pick(f.data);
			n++;
			int64 due = t0 + (int64)n * 1000 / FPS;
			while(produce && msecs() < due) Sleep(2);
		}
	});

	String rtmp = srv.GetRtmpUrl(), flvurl = srv.GetHttpFlvUrl(), mj = srv.GetMjpegUrl(), hls = srv.GetHlsUrl();
	String statusurl = "http://127.0.0.1:" + AsString(base + 1) + "/live/status";
	bool ready = srv.WaitReady(20000);
	check("encoder delivers the first video tag", ready, ready ? String() : srv.GetLastError());
	if(ready) {
		Sleep(1200);   // let a GOP accumulate
		int rc = 0;
		String pr = RunCmd("ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,width,height -of default=nw=1 " +
		                   VideoFfmpegPipe::ShellQuote(rtmp), 20, &rc);
		check("ffprobe rtmp://.../live/pattern -> h264 640x360", rc == 0 && pr.Find("codec_name=h264") >= 0 && pr.Find("width=640") >= 0 &&
		      pr.Find("height=360") >= 0, TrimBoth(pr).Left(120));
		int n = CountFramesVia(rtmp, 40, 25, &rc);
		check("ffmpeg plays 40 frames over RTMP", n == 40 && rc == 0, "frames=" + AsString(n) + " rc=" + AsString(rc));
		n = CountFramesVia(flvurl, 40, 25, &rc);
		check("ffmpeg plays 40 frames over HTTP-FLV", n == 40 && rc == 0, "frames=" + AsString(n) + " rc=" + AsString(rc));
		if(HaveTool("mpv")) {
			RunCmd("mpv --no-config --vo=null --ao=null --really-quiet --frames=30 " + VideoFfmpegPipe::ShellQuote(rtmp), 25, &rc);
			check("mpv plays 30 frames over RTMP", rc == 0, "rc=" + AsString(rc));
			RunCmd("mpv --no-config --vo=null --ao=null --really-quiet --frames=30 " + VideoFfmpegPipe::ShellQuote(flvurl), 25, &rc);
			check("mpv plays 30 frames over HTTP-FLV", rc == 0, "rc=" + AsString(rc));
		}
		else Cout() << "  [SKIP] mpv not installed\n";
		if(HaveTool("ffplay")) {
			RunCmd("ffplay -nodisp -autoexit -v error -fflags nobuffer -t 2 " + VideoFfmpegPipe::ShellQuote(rtmp), 25, &rc);
			check("ffplay plays the RTMP stream for 2 s", rc == 0, "rc=" + AsString(rc));
		}
		n = CountFramesVia(mj, 8, 25, &rc);
		check("ffmpeg reads 8 frames from the MJPEG stream", n == 8 && rc == 0, "frames=" + AsString(n) + " rc=" + AsString(rc));
		if(HaveTool("curl")) {
			String parts = RunCmd("curl -s --max-time 2 " + VideoFfmpegPipe::ShellQuote(mj) + " | grep -a -c 'Content-Type: image/jpeg'", 10, &rc);
			check("curl: MJPEG multipart parts received in 2 s", StrInt(TrimBoth(parts)) >= 15, "parts=" + TrimBoth(parts));
			String snap = AppendFileName(GetTempPath(), "vsm-snap-" + AsString((int)getpid()) + ".jpg");
			RunCmd("curl -s --max-time 5 -o " + VideoFfmpegPipe::ShellQuote(snap) + " " +
			       VideoFfmpegPipe::ShellQuote("http://127.0.0.1:" + AsString(base + 1) + "/live/pattern.jpg"), 10, &rc);
			String jpgdata = LoadFile(snap);
			String dims = RunCmd("ffprobe -v error -show_entries stream=width,height -of csv=p=0 " + VideoFfmpegPipe::ShellQuote(snap), 10);
			check("snapshot /live/pattern.jpg is a 640x360 JPEG", jpgdata.GetCount() > 1000 && (byte)jpgdata[0] == 0xFF && (byte)jpgdata[1] == 0xD8 &&
			      TrimBoth(dims) == "640,360", "bytes=" + AsString(jpgdata.GetCount()) + " dims=" + TrimBoth(dims));
			FileDelete(snap);
			String st = RunCmd("curl -s -o /dev/null -w '%{http_code} %{content_type}' --max-time 5 http://127.0.0.1:" + AsString(base + 1) + "/live/pattern.html", 10);
			check("web page /live/pattern.html is served", st.StartsWith("200 text/html"), TrimBoth(st));
			String nf = RunCmd("curl -s -o /dev/null -w '%{http_code}' --max-time 5 http://127.0.0.1:" + AsString(base + 1) + "/live/nothing.flv", 10);
			check("unknown path -> 404", TrimBoth(nf) == "404", TrimBoth(nf));
		}
		// HLS
		String pl;
		for(int i = 0; i < 60; i++) {
			pl = LoadFile(AppendFileName(srv.GetHlsDir(), "index.m3u8"));
			if(pl.Find(".ts") >= 0) break;
			Sleep(250);
		}
		check("HLS playlist with segments is written", pl.StartsWith("#EXTM3U") && pl.Find("seg") >= 0, TrimBoth(pl).Left(60));
		n = CountFramesVia(hls, 40, 30, &rc);
		check("ffmpeg plays 40 frames over HLS (http .m3u8)", n == 40 && rc == 0, "frames=" + AsString(n) + " rc=" + AsString(rc));
		if(HaveTool("curl")) {
			String code = RunCmd("curl -s -o /dev/null -w '%{http_code} %{content_type}' --max-time 5 " + VideoFfmpegPipe::ShellQuote(hls), 10);
			check("HLS playlist content type", code.StartsWith("200 application/vnd.apple.mpegurl"), TrimBoth(code));
			String evil = RunCmd("curl -s -o /dev/null -w '%{http_code}' --max-time 5 --path-as-is http://127.0.0.1:" + AsString(base + 1) + "/live/pattern/../../etc/passwd", 10);
			check("path traversal is refused", TrimBoth(evil) != "200", TrimBoth(evil));
		}

		// several simultaneous viewers, different protocols
		{
			String cnt = " -frames:v 50 -f null - -progress pipe:1 | awk -F= '/^frame=/{f=$2} END{print f+0}' > ";
			String script = "( ffmpeg -nostdin -v error -i " + VideoFfmpegPipe::ShellQuote(rtmp) + cnt + "/tmp/vsm-par-1.$$ ) & "
			                "( ffmpeg -nostdin -v error -i " + VideoFfmpegPipe::ShellQuote(rtmp) + cnt + "/tmp/vsm-par-2.$$ ) & "
			                "( ffmpeg -nostdin -v error -i " + VideoFfmpegPipe::ShellQuote(flvurl) + cnt + "/tmp/vsm-par-3.$$ ) & "
			                "wait; cat /tmp/vsm-par-1.$$ /tmp/vsm-par-2.$$ /tmp/vsm-par-3.$$; rm -f /tmp/vsm-par-?.$$";
			String o = RunCmd(script, 40, &rc);
			Vector<String> v = Split(TrimBoth(o), '\n');
			bool ok = v.GetCount() == 3;
			for(int i = 0; ok && i < v.GetCount(); i++) ok = StrInt(TrimBoth(v[i])) == 50;
			check("2 x RTMP + 1 x HTTP-FLV viewers at the same time each receive 50 frames", ok, Join(v, ","));
		}

		// slow / stalled client must not disturb the others
		{
			int sfd = socket(AF_INET, SOCK_STREAM, 0);
			int rb = 4096;
			setsockopt(sfd, SOL_SOCKET, SO_RCVBUF, &rb, sizeof(rb));
			sockaddr_in a;
			memset(&a, 0, sizeof(a));
			a.sin_family = AF_INET;
			a.sin_port = htons((uint16)(base + 1));
			inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
			bool conn = connect(sfd, (sockaddr *)&a, sizeof(a)) == 0;
			String rq = "GET /live/pattern.flv HTTP/1.1\r\nHost: x\r\n\r\n";
			if(conn) send(sfd, ~rq, rq.GetCount(), 0);
			LiveStreamStats before = srv.GetStats();
			int64 t0 = msecs();
			int n2 = CountFramesVia(rtmp, 60, 30, &rc);     // fast client while the slow one never reads
			int64 took = msecs() - t0;
			check("fast viewer unaffected by a stalled viewer", conn && n2 == 60 && rc == 0 && took < 12000, "frames=" + AsString(n2) + " in " + AsString(took) + " ms");
			int64 limit = msecs() + 12000;
			LiveStreamStats after = srv.GetStats();
			while(after.slow_disconnects <= before.slow_disconnects && msecs() < limit) {
				Sleep(250);
				after = srv.GetStats();
			}
			check("stalled viewer is disconnected (send timeout)", after.slow_disconnects > before.slow_disconnects,
			      "slow_disconnects " + AsString((int)before.slow_disconnects) + " -> " + AsString((int)after.slow_disconnects) +
			      ", resyncs " + AsString((int)after.slow_resyncs) + ", tags dropped " + AsString((int)after.tags_dropped));
			if(sfd >= 0) close(sfd);
		}

		// client accounting returns to zero once everybody has left
		{
			LiveStreamStats s = srv.GetStats();
			int64 limit = msecs() + 6000;
			while((s.rtmp_clients || s.http_flv_clients || s.mjpeg_clients) && msecs() < limit) {
				Sleep(200);
				s = srv.GetStats();
			}
			check("client counters return to 0 after all viewers disconnect", !s.rtmp_clients && !s.http_flv_clients && !s.mjpeg_clients,
			      Format("rtmp=%d flv=%d mjpeg=%d", s.rtmp_clients, s.http_flv_clients, s.mjpeg_clients));
		}

		// metrics
		{
			LiveStreamStats s = srv.GetStats();
			String json = srv.GetStats().ToJson();
			String http = RunCmd("curl -s --max-time 5 " + VideoFfmpegPipe::ShellQuote(statusurl), 10);
			bool keys = http.Find("\"frames_fed\"") >= 0 && http.Find("\"encode_latency_ms\"") >= 0 && http.Find("\"ring\"") >= 0 &&
			            http.Find("\"slow_disconnects\"") >= 0 && http.Find("\"reader_skipped\"") >= 0;
			check("GET /status returns metrics JSON", keys, http.Left(100));
			check("metrics: frames fed / video tags / ring push rate",
			      s.frames_fed > 100 && s.flv_video_tags > 100 && s.ring.push_fps > 20 && s.ring.push_fps < 30 && s.mjpeg_frames > 50 && s.hls_segments >= 1,
			      Format("fed=%d vtags=%d push_fps=%.1f mjpeg=%d hls_segs=%d", (int)s.frames_fed, (int)s.flv_video_tags, s.ring.push_fps, (int)s.mjpeg_frames, (int)s.hls_segments));
			check("metrics: encoder latency measured and bounded (< 1.5 s)",
			      s.encode_latency_avg_ms > 0 && s.encode_latency_avg_ms < 1500 && s.encode_latency_max_ms < 4000,
			      Format("avg=%.0f ms last=%d ms max=%d ms", s.encode_latency_avg_ms, (int)s.encode_latency_last_ms, (int)s.encode_latency_max_ms));
			check("metrics: feeder keeps up with the ring (no/low skips)", s.frames_skipped_ring < s.frames_fed / 5,
			      Format("skipped=%d fed=%d", (int)s.frames_skipped_ring, (int)s.frames_fed));
			Cout() << "  metrics: " << json << "\n";
		}
	}

	// ---------------- access control + control hook ----------------
	Cout() << "[Live E2] token-protected server and control hook\n";
	{
		LiveStreamConfig c2;
		c2.width = 320; c2.height = 180; c2.fps = 25;
		c2.rtmp_port = 0; c2.http_port = base + 11;
		c2.mjpeg = true; c2.hls = true; c2.flv = true;
		c2.bind_ip = "127.0.0.1";
		c2.token_secret = "unit-test-secret";
		FrameRetentionRing ring2(60);
		LiveStreamServer s2;
		std::atomic<int> got_speed{0};
		s2.SetControlHandler([&](const String& cmd, const VectorMap<String, String>& a) -> String {
			if(cmd == "speed") got_speed = (int)(StrDbl(a.Get("value", String("0"))) * 100);
			return "{\"ok\":true,\"cmd\":\"" + cmd + "\"}";
		});
		bool st = s2.Start(ring2, c2);
		check("token-protected server starts (loopback bind)", st, s2.GetLastError());
		if(st) {
			std::atomic<bool> go{true};
			Thread p2;
			p2.Run([&] {
				uint32 n = 0;
				int64 t0 = msecs();
				Vector<byte> rgb;
				while(go) {
					RenderTestPatternFrame(320, 180, n, 25, rgb);
					VsmFrame f;
					f.width = 320; f.height = 180; f.channels = 3; f.frame_id = n + 1; f.pts_ms = n * 40; f.data = pick(rgb);
					ring2.PushSwap(f);
					rgb = pick(f.data);
					n++;
					while(go && msecs() < t0 + (int64)n * 40) Sleep(2);
				}
			});
			bool rdy = s2.WaitReady(15000);
			check("encoder ready", rdy);
			String hp = "http://127.0.0.1:" + AsString(base + 11);
			String good = MakeLiveToken("unit-test-secret", "live", "pattern", (int64)time(nullptr) + 600);
			String old = MakeLiveToken("unit-test-secret", "live", "pattern", (int64)time(nullptr) - 5);
			String evil = MakeLiveToken("another-secret", "live", "pattern", (int64)time(nullptr) + 600);
			auto code = [&](const String& url) { return TrimBoth(RunCmd("curl -s -o /dev/null -w '%{http_code}' --max-time 5 " + VideoFfmpegPipe::ShellQuote(url), 10)); };
			if(HaveTool("curl") && rdy) {
				check("no token -> 401 on status, jpg, flv, mjpeg, hls, control",
				      code(hp + "/status") == "401" && code(hp + "/live/pattern.jpg") == "401" && code(hp + "/live/pattern.flv") == "401" &&
				      code(hp + "/live/pattern.mjpeg") == "401" && code(hp + "/live/pattern/index.m3u8") == "401" && code(hp + "/live/control?cmd=info") == "401");
				check("expired and wrong-secret tokens -> 401", code(hp + "/status?t=" + old) == "401" && code(hp + "/status?t=" + evil) == "401");
				check("valid token -> 200 on status and snapshot", code(hp + "/live/status?t=" + good) == "200" || code(hp + "/status?t=" + good) == "200");
				check("valid token: snapshot is served", code(hp + "/live/pattern.jpg?t=" + good) == "200");
				String ctl = RunCmd("curl -s --max-time 5 " + VideoFfmpegPipe::ShellQuote(hp + "/live/control?cmd=speed&value=2&t=" + good), 10);
				check("control hook is reached with parsed arguments", ctl.Find("\"cmd\":\"speed\"") >= 0 && got_speed == 200, TrimBoth(ctl));
				check("control without token is refused and not executed", code(hp + "/live/control?cmd=speed&value=4") == "401" && got_speed == 200);
				int pr = 0;
				RunCmd("ffprobe -v error -show_entries stream=codec_name -of default=nw=1 " + VideoFfmpegPipe::ShellQuote(s2.GetHttpFlvUrl() + "?t=" + good), 20, &pr);
				check("player can open the FLV with the token", pr == 0);
				// the playlist must carry the token on every segment so that players can fetch them
				String pl;
				for(int i = 0; i < 40 && pl.Find(".ts") < 0; i++) {
					pl = RunCmd("curl -s --max-time 5 " + VideoFfmpegPipe::ShellQuote(hp + "/live/pattern/index.m3u8?t=" + good), 10);
					if(pl.Find(".ts") < 0) Sleep(250);
				}
				Vector<String> pls = Split(pl, '\n');
				int segs = 0, with_tok = 0;
				for(const String& l : pls)
					if(!l.IsEmpty() && l[0] != '#') { segs++; if(l.Find("?t=" + good) >= 0) with_tok++; }
				check("HLS playlist rewrite appends the token to every segment URI", segs > 0 && segs == with_tok, AsString(segs) + " segments");
				int fr = 0;
				int n = CountFramesVia(hp + "/live/pattern/index.m3u8?t=" + good, 30, 30, &fr);
				check("ffmpeg plays HLS with tokens end-to-end", n == 30 && fr == 0, "frames=" + AsString(n));
			}
			go = false;
			p2.Wait();
		}
		String hd = s2.GetHlsDir();
		s2.Stop();
		DeleteFolderDeep(hd);
	}

	String hlsdir = srv.GetHlsDir();
	produce = false;
	prod.Wait();
	srv.Stop();
	Sleep(200);
	{
		int rc = 0;
		int alive = 0;
#ifdef PLATFORM_LINUX
		{
			FindFile pf("/proc/*");
			while(pf) {
				String name = pf.GetName();
				if(pf.IsFolder() && name.GetCount() && IsDigit(name[0])) {
					String cl = LoadFile(AppendFileName(pf.GetPath(), "cmdline"));
					int z = cl.Find('\0');
					String argv0 = z >= 0 ? cl.Left(z) : cl;
					if(GetFileName(argv0) == "ffmpeg" && cl.Find(hlsdir) >= 0) alive++;
				}
				pf.Next();
			}
		}
		check("encoder process is gone after Stop()", alive == 0, "ffmpeg processes still running: " + AsString(alive));
#endif
		int fd = socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_port = htons((uint16)base);
		inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
		bool refused = connect(fd, (sockaddr *)&a, sizeof(a)) != 0;
		close(fd);
		check("RTMP port is closed after Stop()", refused);
	}
	DeleteFolderDeep(hlsdir);

	Cout() << (fails == 0 ? "All LiveStreamServer tests PASSED.\n" : "LiveStreamServer tests FAILED: " + AsString(fails) + " check(s)\n");
	return fails == 0;
}


#else // PLATFORM_POSIX

bool LiveStreamServer::RunSelfTest(bool end_to_end)
{
	Cout() << "=== LiveStreamServer SelfTest (access tokens only: no live server on this platform) ===\n";
	int64 now = 1000000;
	String t = MakeLiveToken("s3cret", "live", "pattern", now + 60);
	bool ok = HmacSha256Hex("Jefe", "what do ya want for nothing?") == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"
	          && CheckLiveToken("s3cret", "live", "pattern", t, now) && !CheckLiveToken("s3cret", "live", "pattern", t, now + 61)
	          && !CheckLiveToken("other", "live", "pattern", t, now);
	Cout() << (ok ? "  [PASS] " : "  [FAIL] ") << "access tokens\n";
	return ok;
}

#endif // PLATFORM_POSIX

}
