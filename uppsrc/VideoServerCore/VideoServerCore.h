#ifndef _VideoServerCore_VideoServerCore_h_
#define _VideoServerCore_VideoServerCore_h_

// VideoServerCore: the frame server behind the VideoServer program, as a library.
//
//   VideoSource       one producer of frames (red, moving test pattern, image, image
//                     directory, screen, camera, video file / URL / ffmpeg device)
//   VideoCapturePump  the capture thread: grabs from a source, encodes JPEG, publishes
//   VideoFrameStore   the latest frame, the review ring and the shared session state
//   VideoFrameServer  the TCP server speaking the VideoServer wire protocol v1/v2/v3
//   WriteVideoY4m     YUV4MPEG2 output for players (file, FIFO, stdout or TCP)
//
// Wire protocol (little endian), unchanged from the single-file VideoServer:
//   v1  client sends uint32 last_id; server replies uint32 id, uint32 size, payload
//       (size 0 when id <= last_id).
//   v2  client sends "VMS2" + uint32 2; server replies "VMS2" + uint32 2 (0 = refused).
//       Afterwards every reply also carries int64 video_pts_ms and int64 video_loop.
//   v3  client sends "VMS3" + uint32 3; server replies "VMS3" + uint32 3. Enables
//       "VMR3" review requests: int64 pts, int64 loop, int64 range_ms, uint32 max_count;
//       reply "VMR3", uint32 count, then per frame uint32 id, uint32 size, int64 pts,
//       int64 loop, payload.

#include <Core/Core.h>
#include <Draw/Draw.h>
#include <VideoCore/VideoCore.h>

namespace Upp {

// ---------------------------------------------------------------------------
// Protocol constants and payload helpers

enum {
	VIDEO_SERVER_DEFAULT_PORT = 8082,
};

extern const uint32 VIDEO_SERVER_V2_REQUEST_MAGIC; // "VMS2"
extern const uint32 VIDEO_SERVER_V2_REPLY_MAGIC;
extern const uint32 VIDEO_SERVER_V2_VERSION;
extern const uint32 VIDEO_SERVER_V3_REQUEST_MAGIC; // "VMS3"
extern const uint32 VIDEO_SERVER_V3_REPLY_MAGIC;
extern const uint32 VIDEO_SERVER_V3_VERSION;
extern const uint32 VIDEO_SERVER_V3_REVIEW_MAGIC;  // "VMR3"

// "YUV0" + uint32 w + uint32 h + uint32 size + YUYV bytes
String VideoServerYuvPacket(int w, int h, const unsigned char* data, int bytes);

// "VIDEO hh:mm:ss.mmm"; rendered into the JPEG so every consumer sees the source PTS.
String FormatVideoTimecode(int64 timestamp_ms);
void   DrawVideoTimecode(Image& image, int64 timestamp_ms);

bool   ParseScreenRect(const String& text, Rect& out);      // "x,y,w,h"
bool   CollectImageFiles(const String& dir, Vector<String>& files);   // sorted image files
Image  MakeRedImage(int w = 1920, int h = 1080, bool opaque = true);
bool   ReadVideoFrameAtOrAfter(VsmVideoFileFrameSource& decoder, int64 requested_pts_ms,
                               Image& image, String& error);

// Packed RGB24 <-> Image
Image  ImageFromRgb24(const byte* rgb, int w, int h);
void   ImageToRgb24(const Image& img, Vector<byte>& rgb);

// ---------------------------------------------------------------------------
// VideoFrameStore: state shared by the capture thread and the client threads.

struct VideoRetainedFrame : Moveable<VideoRetainedFrame> {
	uint32 id = 0;
	int64  video_timestamp_ms = -1;
	int64  video_loop = -1;
	int64  published_ms = 0;
	String jpeg;
};

class VideoFrameStore : NoCopy {
public:
	VideoFrameStore();

	// Review ring: timestamped (video) frames kept for targeted lookups.
	void   SetReviewRetention(int retention_ms, int64 memory_limit_bytes);
	// Video pull mode: the source advances only after a client has consumed the
	// newest frame. trace_path (optional) receives grant/consume/publish lines.
	void   SetVideoPull(bool on, const String& trace_path = Null);
	bool   IsVideoPull() const               { return video_pull_mode_.load(std::memory_order_relaxed); }
	bool   TakeVideoPullPermit()             { return video_pull_permit_.exchange(false, std::memory_order_relaxed); }
	void   VideoPullTrace(const String& text);

	// Publishes a new payload and returns its id (1, 2, ...).
	uint32 Publish(const String& payload, int64 video_timestamp_ms, int64 video_loop);
	uint32 GetLatestId() const;
	// Latest frame for a client that has seen last_id. data stays empty unless the
	// latest id is newer. In pull mode a repeated request for the latest id grants
	// the source one advance.
	uint32 GetLatest(uint32 last_id, String& data, int64& video_timestamp_ms, int64& video_loop);
	void   FindReview(int64 target_pts_ms, int64 target_loop, int64 range_ms, int max_count,
	                  Vector<VideoRetainedFrame>& out);

	int64  GetPublishedFrames() const        { return stat_frames_.load(std::memory_order_relaxed); }
	int64  GetPublishedBytes() const         { return stat_bytes_.load(std::memory_order_relaxed); }

	// Session state: the server and the pump run while this is true.
	void   SetRunning(bool b)                { running_ = b; }
	bool   IsRunning() const                 { return running_; }

	// Exposed for the review-ring self test (all take the lock).
	void   RetainForTest(uint32 id, int64 pts_ms, int64 loop, const String& jpeg, int64 now_ms);
	void   FindForTest(int64 pts_ms, int64 loop, int64 range_ms, int max_count, Vector<VideoRetainedFrame>& out);
	void   EvictForTest(int64 now_ms);
	bool   IsReviewEmpty() const;

private:
	void   EvictReviewFramesLocked(int64 now_ms);
	void   RetainReviewFrameLocked(uint32 id, int64 pts_ms, int64 loop, const String& jpeg, int64 now_ms);
	void   FindReviewFramesLocked(int64 pts_ms, int64 loop, int64 range_ms, int max_count,
	                              Vector<VideoRetainedFrame>& out);

	mutable Mutex mutex_;
	String  latest_jpeg_;
	uint32  latest_id_ = 0;
	int64   latest_video_timestamp_ms_ = -1;
	int64   latest_video_loop_ = -1;
	Vector<VideoRetainedFrame> review_frames_;
	int64   review_bytes_ = 0;
	int     review_retention_ms_ = 15000;
	int64   review_memory_limit_bytes_ = 256LL * 1024 * 1024;
	uint32  video_pull_last_permitted_id_ = 0;
	std::atomic<bool>  running_;
	std::atomic<int64> stat_frames_;
	std::atomic<int64> stat_bytes_;
	std::atomic<bool>  video_pull_mode_;
	std::atomic<bool>  video_pull_permit_;
	String  video_pull_trace_path_;
	Mutex   video_pull_trace_mutex_;
};

// Review ring check without a network: nearest-PTS lookup and eviction.
bool VideoFrameStoreSelfTest();

// ---------------------------------------------------------------------------
// VideoFrameServer: accepts clients and serves them from a VideoFrameStore.

class VideoFrameServer : NoCopy {
public:
	bool   Listen(int port);                 // false if the port cannot be bound
	int    GetPort() const                   { return port_; }
	String GetErrorDesc() const              { return error_; }
	// Accept loop; returns when store.IsRunning() turns false or the listener fails.
	void   Run(VideoFrameStore& store);

	static void ServeClient(TcpSocket* socket, VideoFrameStore& store);   // takes ownership

private:
	TcpSocket listener_;
	int       port_ = 0;
	String    error_;
};

// ---------------------------------------------------------------------------
// Sources

struct VideoSourceFrame {
	Image  image;          // frame to encode (used when payload is empty)
	String payload;        // ready-to-send payload: camera MJPEG, red YUV packet
	int64  pts_ms = -1;    // source PTS of a video file; -1 for live sources
	int64  loop = -1;      // loop count of a video file; -1 for live sources
	bool   held = false;   // nothing new: do not publish (video --speed < 1, pull mode)
	bool   timecode = false; // draw the PTS timecode into the image before encoding

	void   Clear()         { image = Null; payload.Clear(); pts_ms = loop = -1; held = timecode = false; }
};

class VideoSource {
public:
	virtual ~VideoSource() {}

	virtual String GetName() const = 0;
	// Opens the source. On failure GetLastError() says why.
	virtual bool   Open() = 0;
	// Grabs the next frame. False is fatal (GetLastError() says why); an empty
	// frame with a true return just publishes nothing this round.
	virtual bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) = 0;
	virtual void   Close() {}
	// Line(s) printed to stdout after a successful Open (format, rect, ...).
	virtual String GetOpenInfo() const       { return Null; }
	// Per-frame diagnostics for --debug; empty when the source has none.
	virtual String GetDebugLine(double encode_ms, uint32 latest_id) const { return Null; }
	// Native frame rate after Open(); 0 when the source has none (images, screen).
	virtual int    GetFps() const            { return 0; }

	String GetLastError() const              { return error_; }

protected:
	String error_;
};

class RedVideoSource : public VideoSource {
public:
	explicit RedVideoSource(bool yuv = false) : yuv_(yuv) {}
	String GetName() const override          { return "red"; }
	bool   Open() override                   { return true; }
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;

private:
	bool yuv_;
};

// Moving test pattern (RenderTestPatternFrame), one new frame per Grab.
class PatternVideoSource : public VideoSource {
public:
	explicit PatternVideoSource(Size size = Size(640, 360), int fps = 25) : size_(size), fps_(fps) {}
	String GetName() const override          { return "pattern"; }
	bool   Open() override                   { n_ = 0; return size_.cx > 0 && size_.cy > 0; }
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;
	int    GetFps() const override           { return fps_; }

private:
	Size   size_;
	int    fps_;
	uint32 n_ = 0;
	Vector<byte> rgb_;
};

// Reloads the file for every frame, so edits to the image show up live.
class ImageVideoSource : public VideoSource {
public:
	explicit ImageVideoSource(const String& path) : path_(path) {}
	String GetName() const override          { return "image"; }
	bool   Open() override                   { return true; }
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;

private:
	String path_;
};

// Cycles through the sorted image files of a directory.
class ImageDirVideoSource : public VideoSource {
public:
	explicit ImageDirVideoSource(const String& dir) : dir_(dir) {}
	String GetName() const override          { return "image-dir"; }
	bool   Open() override;
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;
	const Vector<String>& GetFiles() const   { return files_; }

private:
	String         dir_;
	Vector<String> files_;
	int            index_ = 0;
};

// Screen capture: X11 on Linux, GDI on Windows. Elsewhere Open() fails.
class ScreenGrabber : NoCopy {
public:
	ScreenGrabber();
	~ScreenGrabber();

	static bool IsSupported();
	// Full (virtual) screen, clipped to rect when has_rect.
	bool   Open(bool has_rect, const Rect& rect);
	void   Close();
	Image  Grab();
	Rect   GetRect() const                   { return rect_; }
	String GetLastError() const              { return error_; }

private:
	struct Impl;
	One<Impl> impl_;
	Rect   rect_;
	String error_;
};

class ScreenVideoSource : public VideoSource {
public:
	ScreenVideoSource(bool has_rect, const Rect& rect) : has_rect_(has_rect), rect_(rect) {}
	String GetName() const override          { return "screen"; }
	bool   Open() override;
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;
	void   Close() override                  { grabber_.Close(); }
	String GetOpenInfo() const override;

private:
	bool          has_rect_;
	Rect          rect_;
	ScreenGrabber grabber_;
};

struct CameraVideoConfig {
	int    index = 0;            // Windows device index; /dev/video<index> on Linux
	String device;               // Linux: device path, overrides index
	Size   size = Size(1920, 1080);
	int    fps = 30;
};

// Capture device: Media Foundation on Windows (decoded Image), V4L2 MJPEG through
// VideoCapture on Linux (the device's JPEG is served unchanged).
class CameraVideoSource : public VideoSource {
public:
	explicit CameraVideoSource(int device_index);
	explicit CameraVideoSource(const CameraVideoConfig& cfg);
	~CameraVideoSource();
	String GetName() const override          { return "camera"; }
	bool   Open() override;
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;
	void   Close() override;
	String GetOpenInfo() const override      { return info_; }
	int    GetFps() const override;

	// Lists device names in index order (Windows and Linux).
	static Vector<String> GetDeviceList();
	// One decoded frame for self tests; empty on failure.
	Image  GrabImage();

private:
	struct Impl;
	One<Impl> impl_;
	CameraVideoConfig cfg_;
	String info_;
};

struct VideoFileSourceConfig {
	// A file path, or for the ffmpeg backend also a URL (rtmp://, http://, rtsp://, ...),
	// "lavfi:<spec>" (ffmpeg test source) or a V4L2 device path.
	String path;
	bool   start_ms_set = false;
	int64  start_ms = 0;
	double speed = 1.0;      // < 1 holds frames, > 1 skips frames
	bool   loop = true;      // files only; URLs and devices end the source at EOF
	Size   size = Size(0, 0);// devices and lavfi: requested size (0 = 640x480)
	int    fps = 0;          // devices and lavfi: requested rate (0 = 30)
	String backend;          // "libavcodec", "ffmpeg" or empty = libavcodec when built in, else ffmpeg
};

enum VideoInputKind { VIDEO_INPUT_FILE, VIDEO_INPUT_URL, VIDEO_INPUT_LAVFI, VIDEO_INPUT_DEVICE };
VideoInputKind GetVideoInputKind(const String& path);

// Video decoded either in-process (VsmVideoFileFrameSource, libavcodec; needs VideoCore
// built with FFMPEG) or by an ffmpeg child process (VideoFfmpegPipe, POSIX). Files loop forever.
class FileVideoSource : public VideoSource {
public:
	explicit FileVideoSource(const VideoFileSourceConfig& cfg) : cfg_(cfg) {}
	String GetName() const override          { return "video"; }
	bool   Open() override;
	bool   Grab(VideoSourceFrame& frame, VideoFrameStore& store) override;
	void   Close() override;
	String GetOpenInfo() const override      { return info_; }
	String GetDebugLine(double encode_ms, uint32 latest_id) const override;
	int    GetFps() const override;

	// The backend Open() would pick for cfg, or empty with error when there is none.
	static String PickBackend(const VideoFileSourceConfig& cfg, String& error);

private:
	bool   OpenPipe(int64 start_ms);
	bool   NextFrame(Image& img, String& error);
	int64  GetPtsMs() const;
	int64  GetLoopCount() const;
	int64  GetDecodedCount() const;

	VideoFileSourceConfig   cfg_;
	VsmVideoFileFrameSource decoder_;
	bool    use_pipe_ = false;
	One<VideoFfmpegPipe> pipe_;
	VideoInputKind kind_ = VIDEO_INPUT_FILE;
	int64   pipe_base_ms_ = 0;    // pts of the first frame of the current pipe
	int64   pipe_last_pts_ = -1;
	int64   pipe_loops_ = 0;
	int64   pipe_decoded_ = 0;
	Vector<byte> rgb_;
	int     advance_period_ = 1;
	int     advance_count_ = 1;
	int64   iter_ = 0;
	Image   held_;
	bool    advanced_ = true;
	double  decode_ms_ = 0;
	String  info_;
};

// ---------------------------------------------------------------------------
// Decoded frames for the live and Y4M outputs

// The frame as an Image: the image itself, or the JPEG payload decoded. False for a
// YUV payload, a decode error or an empty frame.
bool   VideoSourceFrameToImage(const VideoSourceFrame& frame, Image& out);

// ---------------------------------------------------------------------------
// YUV4MPEG2 (4:4:4) output, playable by mpv, mplayer, ffplay and ffmpeg.

struct VideoY4mOptions {
	int  fps = 25;           // stream header rate and pacing rate
	int  max_frames = 0;     // 0 = until the source ends or running turns false
	bool paced = true;       // wall-clock pacing at fps (scaled by the rate control)
};

// Writes the header for the first frame's size, then frames until the source ends,
// the stream fails or *running turns false. Frames of a different size are rescaled.
// rate (optional) adds speed, pause and stepping; rate_lock guards it if shared.
// Returns the number of frames written; error says why it stopped (empty at max_frames).
int    WriteVideoY4m(Stream& out, VideoSource& source, const VideoY4mOptions& opt,
                     const std::atomic<bool>* running, PlaybackRateControl* rate, Mutex* rate_lock,
                     String& error);
// Serves one Y4M stream per TCP client, max_clients in turn (0 = until *running is false).
bool   RunVideoY4mServer(int port, VideoSource& source, const VideoY4mOptions& opt, int max_clients,
                         const std::atomic<bool>* running, PlaybackRateControl* rate, Mutex* rate_lock);

// ---------------------------------------------------------------------------
// VideoCapturePump: the capture thread.

struct VideoPumpConfig {
	int  fps = 10;
	bool no_touch = false;   // do not rescale to 1920x1080
	bool stats = false;      // print payload stats once per second
	bool debug = false;      // print the source's per-frame debug line
};

class VideoCapturePump : NoCopy {
public:
	~VideoCapturePump()                      { Wait(); }

	// Starts the thread. It opens the source, then grabs and publishes until
	// store.IsRunning() turns false; on any source error it prints the error and
	// clears store.SetRunning(false), which also stops the server.
	void Start(VideoSource& source, VideoFrameStore& store, const VideoPumpConfig& cfg);
	void Wait()                              { thread_.Wait(); }

	// One iteration without pacing; false on a fatal source error. Used by Start and tests.
	static bool Step(VideoSource& source, VideoFrameStore& store, const VideoPumpConfig& cfg);

private:
	void Run(VideoSource& source, VideoFrameStore& store, VideoPumpConfig cfg);

	Thread thread_;
};

}

#endif
