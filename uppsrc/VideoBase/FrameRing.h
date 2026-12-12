#ifndef _VideoBase_FrameRing_h_
#define _VideoBase_FrameRing_h_

// VsmFrame (raw frame with pts and id) and FrameRetentionRing, a thread-safe ring that any number of
// readers can follow at their own pace. Moved from BrownBear VideoServer (written there).

namespace Upp {

// ---------------------------------------------------------------------------
// VsmFrame — In-memory video frame representation
struct VsmFrame : Moveable<VsmFrame> {
	int width = 0;
	int height = 0;
	int channels = 4; // default RGBA
	int64 pts_ms = 0;
	uint32 frame_id = 0;
	Vector<byte> data;

	VsmFrame() {}
	VsmFrame(int w, int h, int ch = 4) { Create(w, h, ch); }

	VsmFrame(const VsmFrame& o) {
		width = o.width;
		height = o.height;
		channels = o.channels;
		pts_ms = o.pts_ms;
		frame_id = o.frame_id;
		data <<= o.data;
	}

	VsmFrame& operator=(const VsmFrame& o) {
		if(this != &o) {
			width = o.width;
			height = o.height;
			channels = o.channels;
			pts_ms = o.pts_ms;
			frame_id = o.frame_id;
			data <<= o.data;
		}
		return *this;
	}

	void Create(int w, int h, int ch = 4) {
		width = w;
		height = h;
		channels = ch;
		data.SetCount(w * h * ch, 0);
	}

	int GetSize() const { return data.GetCount(); }
	bool IsEmpty() const { return data.IsEmpty() || width <= 0 || height <= 0; }
};

// ---------------------------------------------------------------------------
// FrameRingStats — snapshot of ring counters and latency metrics
struct FrameRingStats {
	int     capacity = 0;
	int     count = 0;
	int64   pushed = 0;            // frames accepted into the ring
	int64   rejected = 0;          // frames refused (DROP_NEWEST policy while full)
	int64   evicted = 0;           // frames overwritten (DROP_OLDEST policy)
	int64   evicted_unread = 0;    // evicted frames that no reader ever fetched
	int64   reads = 0;             // successful frame reads (all read APIs)
	double  avg_push_interval_ms = 0;   // moving average of the time between pushes
	double  push_fps = 0;               // 1000 / avg_push_interval_ms
	int64   latest_age_ms = 0;          // now - push time of the newest frame
	double  avg_read_latency_ms = 0;    // mean (read time - push time) over successful reads
	int64   last_read_latency_ms = 0;
	int64   max_read_latency_ms = 0;
	int64   reader_skipped = 0;         // frames that cursor readers missed because they were evicted first
	String  ToString() const;
};

// ---------------------------------------------------------------------------
// FrameRetentionRing (VsmFrameRing) — fixed-capacity, thread-safe ring of frames.
//  * all public methods are safe to call from any thread (internal mutex, frames are copied in/out
//    under the lock, so readers never observe a half-written frame)
//  * every frame gets a monotonically increasing sequence number; cursor readers (ReadNext / WaitNext)
//    keep their own position, so any number of consumers can follow the same ring at their own pace
//  * the drop policy decides what happens on overflow; all drops are counted
class FrameRetentionRing {
public:
	enum DropPolicy {
		DROP_OLDEST = 0,   // overwrite the oldest retained frame (default: always keep the freshest data)
		DROP_NEWEST = 1    // refuse the incoming frame while full (lossless prefix, producer is told)
	};

	FrameRetentionRing(int capacity = 120);

	void SetCapacity(int capacity);
	int GetCapacity() const;
	int GetCount() const;
	bool IsEmpty() const;
	void Clear();                       // drops all retained frames (counters are kept)
	void ResetStats();

	void SetDropPolicy(DropPolicy p);
	DropPolicy GetDropPolicy() const;

	// Producers. Return false only when the frame was refused (DROP_NEWEST while full).
	bool Push(const VsmFrame& frame);
	bool Push(int64 pts_ms, int width, int height, const byte* data, int data_size);
	bool PushSwap(VsmFrame& frame);     // avoids the pixel copy: frame.data is swapped into the ring

	// Random access (index 0 = oldest retained frame).
	bool GetLatest(VsmFrame& out_frame) const;
	bool GetByIndex(int index, VsmFrame& out_frame) const;
	bool FindByFrameId(uint32 frame_id, VsmFrame& out_frame) const;
	// pts lookup: exact match, or with nearest=true the retained frame closest in time
	bool FindByPtsMs(int64 pts_ms, VsmFrame& out_frame, bool nearest = true) const;

	// Cursor readers. cursor is the sequence number of the last frame the reader consumed (start with 0,
	// or GetLatestSeq() to only see new frames). Returns the oldest retained frame newer than the cursor
	// and advances it; skipped (optional) receives how many frames the reader missed because they had
	// already been evicted.
	bool ReadNext(uint64& cursor, VsmFrame& out_frame, int64 *skipped = nullptr);
	bool ReadLatest(uint64& cursor, VsmFrame& out_frame, int64 *skipped = nullptr);   // jump to the newest
	// Same as ReadNext but blocks up to timeout_ms for a new frame.
	bool WaitNext(uint64& cursor, VsmFrame& out_frame, int timeout_ms, int64 *skipped = nullptr);
	uint64 GetLatestSeq() const;
	void Wake();                        // wakes blocked WaitNext callers (used when shutting down)

	int64 GetTotalPushed() const;
	int64 GetTotalDropped() const;      // evicted + rejected
	FrameRingStats GetStats() const;

	// Multi-threaded stress / correctness test (the "FrameRetentionRingTest"). Returns true on success.
	static bool RunSelfTest();

private:
	struct Slot {
		VsmFrame frame;
		uint64   seq = 0;
		int64    push_ms = 0;
		bool     read = false;
	};

	int Index(int logical) const { return (head_ + logical) % capacity_; }   // logical 0 = oldest
	void AccountRead(Slot& s);
	bool InsertLocked(VsmFrame& frame, bool swap);
	bool CopyOutLocked(int logical, VsmFrame& out);
	void EvictOldestLocked();

	mutable Mutex mu_;
	ConditionVariable cv_;
	Array<Slot> slots_;
	int capacity_ = 120;
	int head_ = 0;
	int count_ = 0;
	DropPolicy policy_ = DROP_OLDEST;
	uint64 next_seq_ = 1;
	int64 pushed_ = 0, rejected_ = 0, evicted_ = 0, evicted_unread_ = 0, reads_ = 0, reader_skipped_ = 0;
	int64 last_push_ms_ = 0;
	double avg_push_interval_ms_ = 0;
	double read_latency_sum_ms_ = 0;
	int64 last_read_latency_ms_ = 0, max_read_latency_ms_ = 0;
	bool shutting_down_ = false;
};

typedef FrameRetentionRing VsmFrameRing;


}

#endif
