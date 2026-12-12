#include "VideoCapture.h"

#ifdef PLATFORM_LINUX
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>
#include <unistd.h>
#endif

#include <atomic>

namespace Upp {

String VideoCaptureSize::ToString() const
{
	String s = AsString(width) + "x" + AsString(height);
	if(fps.GetCount())
		s << " @ " << FormatDouble(fps[0], 2);
	return s;
}

const VideoCaptureFormat* VideoCaptureDevice::FindFormat(const String& fourcc) const
{
	for(const VideoCaptureFormat& f : formats)
		if(f.fourcc == fourcc)
			return &f;
	return nullptr;
}

String VideoCaptureStats::ToString() const
{
	return Format("%d packets, %.1f fps, %.1f MB; dropped %d empty, %d corrupt; repaired %d; %d driver errors",
	              packets, fps, bytes / 1048576.0, empty, corrupt, repaired, errors);
}

int CheckMjpegPacket(String& data)
{
	const char* s = data;
	int n = data.GetCount();
	int soi = -1;
	for(int i = 0; i + 2 < n; i++)
		if((byte)s[i] == 0xFF && (byte)s[i + 1] == 0xD8 && (byte)s[i + 2] == 0xFF) {
			soi = i;
			break;
		}
	if(soi < 0)
		return n <= 4 ? MJPEG_PACKET_EMPTY : MJPEG_PACKET_CORRUPT;
	// A real image has at least the quantization and frame headers; an empty
	// "FF D8 FF D9" or a header-only stub is not worth decoding.
	if(n - soi < 128)
		return MJPEG_PACKET_EMPTY;
	if(soi > 0) {
		data = data.Mid(soi);
		return MJPEG_PACKET_REPAIRED;
	}
	return MJPEG_PACKET_OK;
}

int64 VideoCaptureMonotonicUsecs()
{
#ifdef PLATFORM_POSIX
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#else
	return usecs();
#endif
}

#ifdef PLATFORM_LINUX

static String sFourCC(uint32 v)
{
	String s;
	for(int i = 0; i < 4; i++) {
		int c = (v >> (8 * i)) & 0xff;
		if(c > ' ')
			s.Cat(c);
	}
	return s;
}

static int sXioctl(int fd, unsigned long request, void* arg)
{
	int r;
	do
		r = ioctl(fd, request, arg);
	while(r == -1 && errno == EINTR);
	return r;
}

static String sErrno(const char* what, const String& device)
{
	return Format("%s failed on %s: %s", what, device, strerror(errno));
}

static Vector<double> sListFps(int fd, uint32 pixfmt, int w, int h)
{
	Vector<double> fps;
	v4l2_frmivalenum iv;
	for(int i = 0;; i++) {
		memset(&iv, 0, sizeof(iv));
		iv.index = i;
		iv.pixel_format = pixfmt;
		iv.width = w;
		iv.height = h;
		if(sXioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &iv) == -1)
			break;
		if(iv.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
			if(iv.discrete.numerator)
				fps.Add((double)iv.discrete.denominator / iv.discrete.numerator);
		}
		else {
			// Continuous or stepwise: report the fastest rate only.
			if(iv.stepwise.min.numerator)
				fps.Add((double)iv.stepwise.min.denominator / iv.stepwise.min.numerator);
			break;
		}
	}
	Sort(fps, std::greater<double>());
	return fps;
}

static bool sQueryDevice(const String& path, VideoCaptureDevice& out)
{
	int fd = open(path, O_RDWR | O_NONBLOCK);
	if(fd == -1)
		return false;
	v4l2_capability cap;
	memset(&cap, 0, sizeof(cap));
	bool ok = sXioctl(fd, VIDIOC_QUERYCAP, &cap) != -1;
	if(ok) {
		uint32 caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
		ok = (caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING);
	}
	if(ok) {
		out.path = path;
		out.card = String((const char*)cap.card);
		out.bus = String((const char*)cap.bus_info);
		out.driver = String((const char*)cap.driver);
		v4l2_fmtdesc fd_desc;
		for(int i = 0;; i++) {
			memset(&fd_desc, 0, sizeof(fd_desc));
			fd_desc.index = i;
			fd_desc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
			if(sXioctl(fd, VIDIOC_ENUM_FMT, &fd_desc) == -1)
				break;
			VideoCaptureFormat& f = out.formats.Add();
			f.fourcc = sFourCC(fd_desc.pixelformat);
			f.description = String((const char*)fd_desc.description);
			f.compressed = fd_desc.flags & V4L2_FMT_FLAG_COMPRESSED;
			v4l2_frmsizeenum fs;
			for(int j = 0;; j++) {
				memset(&fs, 0, sizeof(fs));
				fs.index = j;
				fs.pixel_format = fd_desc.pixelformat;
				if(sXioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == -1)
					break;
				VideoCaptureSize& s = f.sizes.Add();
				if(fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
					s.width = fs.discrete.width;
					s.height = fs.discrete.height;
				}
				else {
					s.width = fs.stepwise.max_width;
					s.height = fs.stepwise.max_height;
				}
				s.fps = sListFps(fd, fd_desc.pixelformat, s.width, s.height);
				if(fs.type != V4L2_FRMSIZE_TYPE_DISCRETE)
					break;
			}
			Sort(f.sizes, [](const VideoCaptureSize& a, const VideoCaptureSize& b) {
				return a.width * a.height > b.width * b.height;
			});
		}
	}
	close(fd);
	return ok;
}

Vector<VideoCaptureDevice> ListVideoCaptureDevices()
{
	Vector<int> numbers;
	for(FindFile ff("/dev/video*"); ff; ff.Next()) {
		String n = ff.GetName().Mid(5);
		if(n.GetCount() && IsDigit(n[0]))
			numbers.Add(StrInt(n));
	}
	Sort(numbers);
	Vector<VideoCaptureDevice> out;
	for(int n : numbers) {
		VideoCaptureDevice d;
		if(sQueryDevice("/dev/video" + AsString(n), d))
			out.Add(pick(d));
	}
	return out;
}

struct MjpegCapture::Impl {
	struct MapBuf {
		void*  start = nullptr;
		size_t length = 0;
	};

	mutable Mutex             lock;
	mutable ConditionVariable cond;
	VideoPacket               latest;
	VideoCaptureStats         stats;
	String                    last_error;

	Mutex                     sink_lock;
	ArrayMap<int, Sink>       sinks;
	int                       next_sink = 1;

	Thread                    thread;
	std::atomic<bool>         running { false };
	std::atomic<bool>         stop { false };

	int                       fd = -1;
	Vector<MapBuf>            buffers;
	Size                      size = Null;
	int                       fps = 0;
	String                    device;

	int64                     fps_window_start = 0;
	int                       fps_window_count = 0;

	bool Open(const VideoCaptureConfig& cfg);
	void Close();
	void Run();
	void SetError(const String& e) { Mutex::Lock __(lock); last_error = e; }
};

bool MjpegCapture::Impl::Open(const VideoCaptureConfig& cfg)
{
	device = cfg.device;
	fd = open(device, O_RDWR | O_NONBLOCK);
	if(fd == -1) {
		SetError(sErrno("open", device));
		return false;
	}
	v4l2_capability cap;
	memset(&cap, 0, sizeof(cap));
	if(sXioctl(fd, VIDIOC_QUERYCAP, &cap) == -1) {
		SetError(sErrno("VIDIOC_QUERYCAP", device));
		return false;
	}
	uint32 caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
	if(!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING)) {
		SetError(device + " does not support video capture streaming");
		return false;
	}

	v4l2_format fmt;
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	fmt.fmt.pix.width = cfg.width;
	fmt.fmt.pix.height = cfg.height;
	fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
	fmt.fmt.pix.field = V4L2_FIELD_ANY;
	if(sXioctl(fd, VIDIOC_S_FMT, &fmt) == -1) {
		SetError(sErrno("VIDIOC_S_FMT (MJPEG)", device) +
		         (errno == EBUSY ? " - the device is in use by another program" : ""));
		return false;
	}
	if(fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG) {
		SetError(device + " does not offer MJPEG");
		return false;
	}
	size = Size((int)fmt.fmt.pix.width, (int)fmt.fmt.pix.height);

	fps = 0;
	if(cfg.fps > 0) {
		v4l2_streamparm parm;
		memset(&parm, 0, sizeof(parm));
		parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		parm.parm.capture.timeperframe.numerator = 1;
		parm.parm.capture.timeperframe.denominator = cfg.fps;
		if(sXioctl(fd, VIDIOC_S_PARM, &parm) != -1 && parm.parm.capture.timeperframe.numerator)
			fps = parm.parm.capture.timeperframe.denominator / parm.parm.capture.timeperframe.numerator;
	}

	v4l2_requestbuffers req;
	memset(&req, 0, sizeof(req));
	req.count = clamp(cfg.buffers, 2, 32);
	req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	req.memory = V4L2_MEMORY_MMAP;
	if(sXioctl(fd, VIDIOC_REQBUFS, &req) == -1 || req.count < 2) {
		SetError(sErrno("VIDIOC_REQBUFS", device));
		return false;
	}
	buffers.SetCount(req.count);
	for(int i = 0; i < (int)req.count; i++) {
		v4l2_buffer buf;
		memset(&buf, 0, sizeof(buf));
		buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		buf.memory = V4L2_MEMORY_MMAP;
		buf.index = i;
		if(sXioctl(fd, VIDIOC_QUERYBUF, &buf) == -1) {
			SetError(sErrno("VIDIOC_QUERYBUF", device));
			return false;
		}
		void* start = mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
		if(start == MAP_FAILED) {
			SetError(sErrno("mmap", device));
			return false;
		}
		buffers[i].start = start;
		buffers[i].length = buf.length;
		if(sXioctl(fd, VIDIOC_QBUF, &buf) == -1) {
			SetError(sErrno("VIDIOC_QBUF", device));
			return false;
		}
	}
	v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	if(sXioctl(fd, VIDIOC_STREAMON, &type) == -1) {
		SetError(sErrno("VIDIOC_STREAMON", device));
		return false;
	}
	return true;
}

void MjpegCapture::Impl::Close()
{
	if(fd == -1)
		return;
	v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	sXioctl(fd, VIDIOC_STREAMOFF, &type);
	for(MapBuf& b : buffers)
		if(b.start && b.length)
			munmap(b.start, b.length);
	buffers.Clear();
	close(fd);
	fd = -1;
}

void MjpegCapture::Impl::Run()
{
	uint32 next_id = 1;
	fps_window_start = VideoCaptureMonotonicUsecs();
	fps_window_count = 0;
	while(!stop) {
		pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int r = poll(&pfd, 1, 200);
		if(r < 0) {
			if(errno == EINTR)
				continue;
			SetError(sErrno("poll", device));
			break;
		}
		if(r == 0)
			continue;
		if(pfd.revents & (POLLERR | POLLHUP)) {
			SetError(device + " stopped delivering frames (unplugged?)");
			break;
		}
		v4l2_buffer buf;
		memset(&buf, 0, sizeof(buf));
		buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		buf.memory = V4L2_MEMORY_MMAP;
		if(sXioctl(fd, VIDIOC_DQBUF, &buf) == -1) {
			if(errno == EAGAIN)
				continue;
			if(errno == ENODEV) {
				SetError(device + " disappeared");
				break;
			}
			Mutex::Lock __(lock);
			stats.errors++;
			continue;
		}

		int64 now = VideoCaptureMonotonicUsecs();
		VideoPacket p;
		bool ok = buf.index < (uint32)buffers.GetCount() && buf.bytesused > 0 &&
		          !(buf.flags & V4L2_BUF_FLAG_ERROR);
		if(ok) {
			p.data = String((const char*)buffers[buf.index].start, buf.bytesused);
			bool mono = (buf.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
			int64 drv = (int64)buf.timestamp.tv_sec * 1000000 + buf.timestamp.tv_usec;
			p.ts_us = mono && drv > 0 ? drv : now;
			p.width = size.cx;
			p.height = size.cy;
		}
		if(sXioctl(fd, VIDIOC_QBUF, &buf) == -1) {
			Mutex::Lock __(lock);
			stats.errors++;
		}
		if(!ok) {
			Mutex::Lock __(lock);
			stats.errors++;
			continue;
		}
		int check = CheckMjpegPacket(p.data);
		if(check == MJPEG_PACKET_EMPTY || check == MJPEG_PACKET_CORRUPT) {
			Mutex::Lock __(lock);
			(check == MJPEG_PACKET_EMPTY ? stats.empty : stats.corrupt)++;
			continue;
		}
		if(check == MJPEG_PACKET_REPAIRED) {
			Mutex::Lock __(lock);
			stats.repaired++;
		}
		p.id = next_id++;

		{
			Mutex::Lock __(sink_lock);
			for(int i = 0; i < sinks.GetCount(); i++)
				sinks[i](p);
		}

		Mutex::Lock __(lock);
		stats.packets++;
		stats.bytes += p.data.GetCount();
		stats.last_ts_us = p.ts_us;
		fps_window_count++;
		if(now - fps_window_start >= 1000000) {
			stats.fps = fps_window_count * 1e6 / (now - fps_window_start);
			fps_window_start = now;
			fps_window_count = 0;
		}
		latest = pick(p);
		cond.Broadcast();
	}
	running = false;
	cond.Broadcast();
}

MjpegCapture::MjpegCapture() : impl_(new Impl) {}

MjpegCapture::~MjpegCapture() { Stop(); }

bool MjpegCapture::Start(const VideoCaptureConfig& cfg)
{
	Stop();
	{
		Mutex::Lock __(impl_->lock);
		impl_->latest = VideoPacket();
		impl_->stats = VideoCaptureStats();
		impl_->last_error.Clear();
	}
	if(!impl_->Open(cfg)) {
		impl_->Close();
		return false;
	}
	impl_->stop = false;
	impl_->running = true;
	impl_->thread.Run([this] { impl_->Run(); });
	return true;
}

void MjpegCapture::Stop()
{
	impl_->stop = true;
	if(impl_->thread.IsOpen())
		impl_->thread.Wait();
	impl_->running = false;
	impl_->Close();
}

#else // !PLATFORM_LINUX

Vector<VideoCaptureDevice> ListVideoCaptureDevices() { return Vector<VideoCaptureDevice>(); }

struct MjpegCapture::Impl {
	mutable Mutex             lock;
	mutable ConditionVariable cond;
	VideoPacket               latest;
	VideoCaptureStats         stats;
	String                    last_error = "V4L2 capture is supported on Linux only";
	Mutex                     sink_lock;
	ArrayMap<int, Sink>       sinks;
	int                       next_sink = 1;
	std::atomic<bool>         running { false };
	Size                      size = Null;
	int                       fps = 0;
	String                    device;
};

MjpegCapture::MjpegCapture() : impl_(new Impl) {}
MjpegCapture::~MjpegCapture() {}
bool MjpegCapture::Start(const VideoCaptureConfig& cfg) { impl_->device = cfg.device; return false; }
void MjpegCapture::Stop() {}

#endif

bool MjpegCapture::IsRunning() const { return impl_->running; }

bool MjpegCapture::GetLatest(VideoPacket& out, uint32 newer_than) const
{
	Mutex::Lock __(impl_->lock);
	if(impl_->latest.id == 0 || impl_->latest.id <= newer_than)
		return false;
	out.data = impl_->latest.data;
	out.id = impl_->latest.id;
	out.ts_us = impl_->latest.ts_us;
	out.width = impl_->latest.width;
	out.height = impl_->latest.height;
	return true;
}

bool MjpegCapture::WaitLatest(VideoPacket& out, uint32 newer_than, int timeout_ms) const
{
	int64 end = msecs() + timeout_ms;
	Mutex::Lock __(impl_->lock);
	while(impl_->latest.id == 0 || impl_->latest.id <= newer_than) {
		if(!impl_->running)
			return false;
		int left = (int)(end - msecs());
		if(left <= 0)
			return false;
		impl_->cond.Wait(impl_->lock, left);
	}
	out.data = impl_->latest.data;
	out.id = impl_->latest.id;
	out.ts_us = impl_->latest.ts_us;
	out.width = impl_->latest.width;
	out.height = impl_->latest.height;
	return true;
}

int MjpegCapture::AddSink(Sink sink)
{
	Mutex::Lock __(impl_->sink_lock);
	int id = impl_->next_sink++;
	impl_->sinks.Add(id, pick(sink));
	return id;
}

void MjpegCapture::RemoveSink(int sink_id)
{
	Mutex::Lock __(impl_->sink_lock);
	int i = impl_->sinks.Find(sink_id);
	if(i >= 0)
		impl_->sinks.Remove(i);
}

Size MjpegCapture::GetSize() const { return impl_->size; }
int MjpegCapture::GetFps() const { return impl_->fps; }
String MjpegCapture::GetDevice() const { return impl_->device; }

String MjpegCapture::GetLastError() const
{
	Mutex::Lock __(impl_->lock);
	return impl_->last_error;
}

VideoCaptureStats MjpegCapture::GetStats() const
{
	Mutex::Lock __(impl_->lock);
	return impl_->stats;
}

bool VideoCaptureSelfTest(String& failure)
{
	VideoCaptureSize s;
	s.width = 1920;
	s.height = 1080;
	s.fps << 60 << 30;
	if(s.ToString() != "1920x1080 @ 60") {
		failure = "VideoCaptureSize::ToString: " + s.ToString();
		return false;
	}
	VideoCaptureDevice d;
	d.path = "/dev/video9";
	if(d.GetLabel() != "/dev/video9") {
		failure = "VideoCaptureDevice::GetLabel without card: " + d.GetLabel();
		return false;
	}
	d.card = "Card";
	if(d.GetLabel() != "Card (/dev/video9)") {
		failure = "VideoCaptureDevice::GetLabel: " + d.GetLabel();
		return false;
	}
	{
		String jpeg = String("\xff\xd8\xff\xe0", 4) + String('x', 200) + String("\xff\xd9", 2);
		String t = jpeg;
		if(CheckMjpegPacket(t) != MJPEG_PACKET_OK || t != jpeg) {
			failure = "CheckMjpegPacket: clean packet not OK";
			return false;
		}
		t = String("\x14\x50\x01\x45\x00", 5) + jpeg;
		if(CheckMjpegPacket(t) != MJPEG_PACKET_REPAIRED || t != jpeg) {
			failure = "CheckMjpegPacket: leading garbage not removed";
			return false;
		}
		t = String("\xff\xd8\xff\xd9", 4);
		if(CheckMjpegPacket(t) != MJPEG_PACKET_EMPTY) {
			failure = "CheckMjpegPacket: empty FFD8FFD9 not detected";
			return false;
		}
		t = String('x', 5000);
		if(CheckMjpegPacket(t) != MJPEG_PACKET_CORRUPT) {
			failure = "CheckMjpegPacket: packet without SOI not corrupt";
			return false;
		}
	}
	int64 a = VideoCaptureMonotonicUsecs();
	int64 b = VideoCaptureMonotonicUsecs();
	if(b < a) {
		failure = "monotonic clock went backwards";
		return false;
	}
	MjpegCapture cap;
	VideoCaptureConfig cfg;
	cfg.device = "/dev/video-does-not-exist";
	if(cap.Start(cfg)) {
		failure = "Start succeeded on a missing device";
		return false;
	}
	if(cap.GetLastError().IsEmpty() || cap.IsRunning()) {
		failure = "missing device left no error or kept running";
		return false;
	}
	VideoPacket p;
	if(cap.GetLatest(p, 0)) {
		failure = "GetLatest returned a packet after a failed Start";
		return false;
	}
	ListVideoCaptureDevices(); // must not crash without hardware
	return true;
}

}
