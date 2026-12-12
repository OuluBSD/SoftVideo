#ifndef _VideoCapture_VideoCapture_h_
#define _VideoCapture_VideoCapture_h_

#include <Core/Core.h>

// VideoCapture: in-process capture from V4L2 devices (USB cameras, HDMI capture
// cards) without a server or an ffmpeg child process.
//
// One reader thread owns the device. It keeps only the newest compressed
// packet for readers that want "the latest frame" (displays), and hands every
// packet to registered sinks (recorders), so the device is opened once and
// shared by everything in the process.
//
// Timestamps are monotonic microseconds: the driver timestamp when the driver
// marks it monotonic, otherwise the monotonic clock at dequeue. They are never
// derived from a frame count.

namespace Upp {

struct VideoCaptureSize : Moveable<VideoCaptureSize> {
	int            width = 0;
	int            height = 0;
	Vector<double> fps;           // discrete frame rates, highest first; empty if unknown

	String ToString() const;
	void   Jsonize(JsonIO& jio)   { jio("width", width)("height", height)("fps", fps); }
};

struct VideoCaptureFormat : Moveable<VideoCaptureFormat> {
	String                   fourcc;       // e.g. "MJPG", "YUYV"
	String                   description;
	bool                     compressed = false;
	Vector<VideoCaptureSize> sizes;        // largest first

	void Jsonize(JsonIO& jio) {
		jio("fourcc", fourcc)("description", description)("compressed", compressed)("sizes", sizes);
	}
};

struct VideoCaptureDevice : Moveable<VideoCaptureDevice> {
	String                     path;       // /dev/videoN
	String                     card;       // human readable name from the driver
	String                     bus;
	String                     driver;
	Vector<VideoCaptureFormat> formats;

	const VideoCaptureFormat* FindFormat(const String& fourcc) const;
	String                    GetLabel() const { return card.IsEmpty() ? path : card + " (" + path + ")"; }
	void Jsonize(JsonIO& jio) {
		jio("path", path)("card", card)("bus", bus)("driver", driver)("formats", formats);
	}
};

// Lists V4L2 devices that can stream video capture. Metadata-only nodes that a
// capture card also creates (e.g. the second /dev/videoN) are left out.
Vector<VideoCaptureDevice> ListVideoCaptureDevices();

int64 VideoCaptureMonotonicUsecs();

struct VideoCaptureConfig {
	String device  = "/dev/video0";
	int    width   = 1920;
	int    height  = 1080;
	int    fps     = 30;
	int    buffers = 4;

	void Jsonize(JsonIO& jio) {
		jio("device", device)("width", width)("height", height)("fps", fps)("buffers", buffers);
	}
};

struct VideoPacket : Moveable<VideoPacket> {
	String data;          // one complete compressed frame (MJPEG: a JPEG image)
	uint32 id = 0;        // 1, 2, 3, ... for one Start(); 0 means "none"
	int64  ts_us = 0;     // monotonic microseconds, see VideoCaptureMonotonicUsecs
	int    width = 0;
	int    height = 0;
};

// Capture cards do not always deliver clean JPEGs: some send an empty image
// (FF D8 FF D9) when they have no new frame, and the first buffer after
// STREAMON can start with the tail of an older frame. Checks and repairs one
// packet in place. A JPEG start marker cannot appear inside entropy-coded data,
// so trimming to the first FF D8 FF is safe.
enum {
	MJPEG_PACKET_OK = 0,
	MJPEG_PACKET_REPAIRED,     // leading garbage removed
	MJPEG_PACKET_EMPTY,        // no image data; drop
	MJPEG_PACKET_CORRUPT,      // no JPEG start marker; drop
};
int CheckMjpegPacket(String& data);

struct VideoCaptureStats {
	int64  packets = 0;        // delivered packets
	int64  bytes = 0;
	int64  errors = 0;         // driver errors
	int64  empty = 0;          // empty packets dropped (MJPEG_PACKET_EMPTY)
	int64  repaired = 0;       // packets with leading garbage removed
	int64  corrupt = 0;        // packets dropped without a JPEG start marker
	double fps = 0;            // measured over roughly the last second
	int64  last_ts_us = 0;

	String ToString() const;
};

// V4L2 MJPEG capture (Linux). Other platforms report "not supported".
class MjpegCapture : NoCopy {
public:
	typedef Function<void (const VideoPacket&)> Sink;

	MjpegCapture();
	~MjpegCapture();

	bool   Start(const VideoCaptureConfig& cfg);
	void   Stop();
	bool   IsRunning() const;

	// The newest packet with an id greater than newer_than. False if there is none.
	bool   GetLatest(VideoPacket& out, uint32 newer_than) const;
	// Like GetLatest, but waits up to timeout_ms for a newer packet.
	bool   WaitLatest(VideoPacket& out, uint32 newer_than, int timeout_ms) const;

	// Sinks are called on the reader thread for every packet, in order. Keep them
	// short (copy or queue the data); a slow sink delays the device. Thread safe.
	int    AddSink(Sink sink);
	void   RemoveSink(int sink_id);

	Size   GetSize() const;              // negotiated size, valid after Start
	int    GetFps() const;               // negotiated frame rate, 0 if unknown
	String GetDevice() const;
	String GetLastError() const;
	VideoCaptureStats GetStats() const;

private:
	struct Impl;
	One<Impl> impl_;
};

// Headless self test that needs no hardware (formatting, enumeration does not crash).
bool VideoCaptureSelfTest(String& failure);

}

#endif
