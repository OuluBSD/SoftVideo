#include "VideoBase.h"

using namespace Upp;

NAMESPACE_UPP

String FrameRingStats::ToString() const
{
	return Format("count=%d/%d pushed=%d rejected=%d evicted=%d (unread %d) reads=%d fps=%.1f age=%d ms "
	              "read-latency avg=%.2f last=%d max=%d ms reader-skipped=%d",
	              count, capacity, (int)pushed, (int)rejected, (int)evicted, (int)evicted_unread, (int)reads,
	              push_fps, (int)latest_age_ms, avg_read_latency_ms, (int)last_read_latency_ms,
	              (int)max_read_latency_ms, (int)reader_skipped);
}

FrameRetentionRing::FrameRetentionRing(int capacity)
{
	capacity_ = capacity > 0 ? capacity : 120;
	slots_.SetCount(capacity_);
}

void FrameRetentionRing::SetCapacity(int capacity)
{
	if(capacity < 1) capacity = 1;
	Mutex::Lock __(mu_);
	if(capacity == capacity_) return;
	// Re-linearize the retained frames (newest ones win when shrinking).
	Array<Slot> n;
	n.SetCount(capacity);
	int keep = min(count_, capacity);
	int skip = count_ - keep;
	for(int i = 0; i < skip; i++) {
		Slot& s = slots_[Index(i)];
		evicted_++;
		if(!s.read) evicted_unread_++;
	}
	for(int i = 0; i < keep; i++) {
		Slot& s = slots_[Index(skip + i)];
		Slot& d = n[i];
		d.frame.width = s.frame.width; d.frame.height = s.frame.height; d.frame.channels = s.frame.channels;
		d.frame.pts_ms = s.frame.pts_ms; d.frame.frame_id = s.frame.frame_id;
		Swap(d.frame.data, s.frame.data);
		d.seq = s.seq; d.push_ms = s.push_ms; d.read = s.read;
	}
	slots_ = pick(n);
	capacity_ = capacity;
	head_ = 0;
	count_ = keep;
}

int FrameRetentionRing::GetCapacity() const { Mutex::Lock __(mu_); return capacity_; }
int FrameRetentionRing::GetCount() const { Mutex::Lock __(mu_); return count_; }
bool FrameRetentionRing::IsEmpty() const { Mutex::Lock __(mu_); return count_ == 0; }

void FrameRetentionRing::Clear()
{
	Mutex::Lock __(mu_);
	for(int i = 0; i < count_; i++) {
		Slot& s = slots_[Index(i)];
		s.frame.data.Clear();
	}
	head_ = 0;
	count_ = 0;
}

void FrameRetentionRing::ResetStats()
{
	Mutex::Lock __(mu_);
	pushed_ = rejected_ = evicted_ = evicted_unread_ = reads_ = reader_skipped_ = 0;
	last_push_ms_ = 0;
	avg_push_interval_ms_ = 0;
	read_latency_sum_ms_ = 0;
	last_read_latency_ms_ = max_read_latency_ms_ = 0;
}

void FrameRetentionRing::SetDropPolicy(DropPolicy p) { Mutex::Lock __(mu_); policy_ = p; }
FrameRetentionRing::DropPolicy FrameRetentionRing::GetDropPolicy() const { Mutex::Lock __(mu_); return policy_; }

void FrameRetentionRing::EvictOldestLocked()
{
	Slot& s = slots_[head_];
	evicted_++;
	if(!s.read) evicted_unread_++;
	head_ = (head_ + 1) % capacity_;
	count_--;
}

bool FrameRetentionRing::InsertLocked(VsmFrame& frame, bool swap)
{
	if(count_ >= capacity_) {
		if(policy_ == DROP_NEWEST) {
			rejected_++;
			return false;
		}
		EvictOldestLocked();
	}
	Slot& s = slots_[Index(count_)];
	s.frame.width = frame.width; s.frame.height = frame.height; s.frame.channels = frame.channels;
	s.frame.pts_ms = frame.pts_ms; s.frame.frame_id = frame.frame_id;
	if(swap) Swap(s.frame.data, frame.data);
	else s.frame.data <<= frame.data;
	s.seq = next_seq_++;
	int64 now = msecs();
	s.push_ms = now;
	s.read = false;
	count_++;
	pushed_++;
	if(last_push_ms_ > 0) {
		double dt = (double)(now - last_push_ms_);
		avg_push_interval_ms_ = avg_push_interval_ms_ <= 0 ? dt : avg_push_interval_ms_ * 0.9 + dt * 0.1;
	}
	last_push_ms_ = now;
	return true;
}

bool FrameRetentionRing::Push(const VsmFrame& frame)
{
	bool ok;
	{
		Mutex::Lock __(mu_);
		VsmFrame& f = const_cast<VsmFrame&>(frame);   // not modified when swap == false
		ok = InsertLocked(f, false);
	}
	if(ok) cv_.Broadcast();
	return ok;
}

bool FrameRetentionRing::PushSwap(VsmFrame& frame)
{
	bool ok;
	{
		Mutex::Lock __(mu_);
		ok = InsertLocked(frame, true);
	}
	if(ok) cv_.Broadcast();
	return ok;
}

bool FrameRetentionRing::Push(int64 pts_ms, int width, int height, const byte* data, int data_size)
{
	VsmFrame f;
	f.width = width;
	f.height = height;
	f.pts_ms = pts_ms;
	f.frame_id = (uint32)(GetTotalPushed() + 1);
	if(data && data_size > 0) {
		f.data.SetCount(data_size);
		memcpy(f.data.Begin(), data, data_size);
	}
	return PushSwap(f);
}

void FrameRetentionRing::AccountRead(Slot& s)
{
	s.read = true;
	reads_++;
	int64 lat = msecs() - s.push_ms;
	last_read_latency_ms_ = lat;
	if(lat > max_read_latency_ms_) max_read_latency_ms_ = lat;
	read_latency_sum_ms_ += (double)lat;
}

bool FrameRetentionRing::CopyOutLocked(int logical, VsmFrame& out)
{
	if(logical < 0 || logical >= count_) return false;
	Slot& s = slots_[Index(logical)];
	out = s.frame;
	AccountRead(s);
	return true;
}

bool FrameRetentionRing::GetLatest(VsmFrame& out) const
{
	Mutex::Lock __(mu_);
	return const_cast<FrameRetentionRing*>(this)->CopyOutLocked(count_ - 1, out);
}

bool FrameRetentionRing::GetByIndex(int index, VsmFrame& out) const
{
	Mutex::Lock __(mu_);
	return const_cast<FrameRetentionRing*>(this)->CopyOutLocked(index, out);
}

bool FrameRetentionRing::FindByFrameId(uint32 frame_id, VsmFrame& out) const
{
	Mutex::Lock __(mu_);
	FrameRetentionRing *self = const_cast<FrameRetentionRing*>(this);
	for(int i = count_ - 1; i >= 0; i--)
		if(slots_[Index(i)].frame.frame_id == frame_id)
			return self->CopyOutLocked(i, out);
	return false;
}

bool FrameRetentionRing::FindByPtsMs(int64 pts_ms, VsmFrame& out, bool nearest) const
{
	Mutex::Lock __(mu_);
	FrameRetentionRing *self = const_cast<FrameRetentionRing*>(this);
	int best = -1;
	int64 best_d = 0;
	for(int i = 0; i < count_; i++) {
		int64 d = slots_[Index(i)].frame.pts_ms - pts_ms;
		if(d < 0) d = -d;
		if(best < 0 || d < best_d) {
			best = i;
			best_d = d;
		}
	}
	if(best < 0 || (!nearest && best_d != 0)) return false;
	return self->CopyOutLocked(best, out);
}

bool FrameRetentionRing::ReadNext(uint64& cursor, VsmFrame& out, int64 *skipped)
{
	Mutex::Lock __(mu_);
	if(skipped) *skipped = 0;
	if(count_ == 0) return false;
	uint64 oldest_seq = slots_[head_].seq;
	uint64 newest_seq = slots_[Index(count_ - 1)].seq;
	if(cursor >= newest_seq) return false;
	int logical;
	if(cursor + 1 < oldest_seq) {      // the reader fell behind: frames [cursor+1, oldest_seq) are gone
		int64 miss = (int64)(oldest_seq - cursor - 1);
		reader_skipped_ += miss;
		if(skipped) *skipped = miss;
		logical = 0;
	}
	else
		logical = (int)(cursor + 1 - oldest_seq);    // seqs are consecutive inside the ring
	Slot& s = slots_[Index(logical)];
	out = s.frame;
	AccountRead(s);
	cursor = s.seq;
	return true;
}

bool FrameRetentionRing::ReadLatest(uint64& cursor, VsmFrame& out, int64 *skipped)
{
	Mutex::Lock __(mu_);
	if(skipped) *skipped = 0;
	if(count_ == 0) return false;
	Slot& s = slots_[Index(count_ - 1)];
	if(cursor >= s.seq) return false;
	int64 miss = (int64)(s.seq - cursor - 1);
	reader_skipped_ += miss;
	if(skipped) *skipped = miss;
	out = s.frame;
	AccountRead(s);
	cursor = s.seq;
	return true;
}

bool FrameRetentionRing::WaitNext(uint64& cursor, VsmFrame& out, int timeout_ms, int64 *skipped)
{
	int64 deadline = msecs() + timeout_ms;
	for(;;) {
		if(ReadNext(cursor, out, skipped)) return true;
		int64 left = deadline - msecs();
		if(left <= 0) return false;
		Mutex::Lock __(mu_);
		if(count_ > 0 && cursor < slots_[Index(count_ - 1)].seq) continue;   // a frame arrived meanwhile
		cv_.Wait(mu_, (int)min<int64>(left, 100));
	}
}

uint64 FrameRetentionRing::GetLatestSeq() const
{
	Mutex::Lock __(mu_);
	return count_ ? slots_[Index(count_ - 1)].seq : next_seq_ - 1;
}

void FrameRetentionRing::Wake()
{
	cv_.Broadcast();
}

int64 FrameRetentionRing::GetTotalPushed() const { Mutex::Lock __(mu_); return pushed_; }
int64 FrameRetentionRing::GetTotalDropped() const { Mutex::Lock __(mu_); return evicted_ + rejected_; }

FrameRingStats FrameRetentionRing::GetStats() const
{
	Mutex::Lock __(mu_);
	FrameRingStats st;
	st.capacity = capacity_;
	st.count = count_;
	st.pushed = pushed_;
	st.rejected = rejected_;
	st.evicted = evicted_;
	st.evicted_unread = evicted_unread_;
	st.reads = reads_;
	st.reader_skipped = reader_skipped_;
	st.avg_push_interval_ms = avg_push_interval_ms_;
	st.push_fps = avg_push_interval_ms_ > 0 ? 1000.0 / avg_push_interval_ms_ : 0;
	st.latest_age_ms = count_ ? msecs() - slots_[Index(count_ - 1)].push_ms : 0;
	st.avg_read_latency_ms = reads_ ? read_latency_sum_ms_ / (double)reads_ : 0;
	st.last_read_latency_ms = last_read_latency_ms_;
	st.max_read_latency_ms = max_read_latency_ms_;
	return st;
}

// ---------------------------------------------------------------------------
// FrameRetentionRingTest
// Frames carry their id in every byte of the payload so that a torn / mixed read is detectable.
static bool CheckFrame(const VsmFrame& f, int w, int h)
{
	if(f.width != w || f.height != h || f.data.GetCount() != w * h * 3) return false;
	byte v = (byte)(f.frame_id * 7 + 3);
	// check first/last/middle bytes plus a stride through the payload
	for(int i = 0; i < f.data.GetCount(); i += 97)
		if(f.data[i] != v) return false;
	return f.data[f.data.GetCount() - 1] == v && f.pts_ms == (int64)f.frame_id * 40;
}

static void MakeTestFrame(VsmFrame& f, uint32 id, int w, int h)
{
	f.Create(w, h, 3);
	f.frame_id = id;
	f.pts_ms = (int64)id * 40;
	memset(f.data.Begin(), (byte)(id * 7 + 3), f.data.GetCount());
}

bool FrameRetentionRing::RunSelfTest()
{
	Cout() << "=== FrameRetentionRingTest ===\n";
	const int W = 32, H = 24;

	{
		Cout() << "[Ring 1] capacity, FIFO eviction, indexing, lookups by id / pts... ";
		FrameRetentionRing ring(5);
		if(ring.GetCapacity() != 5 || !ring.IsEmpty() || FrameRetentionRing().GetCapacity() != 120) {
			Cout() << "FAILED: initial state / default capacity 120\n";
			return false;
		}
		for(uint32 i = 1; i <= 8; i++) {
			VsmFrame f;
			MakeTestFrame(f, i, W, H);
			ring.Push(f);
		}
		VsmFrame o, l, x;
		if(ring.GetCount() != 5 || ring.GetTotalPushed() != 8 || ring.GetTotalDropped() != 3 ||
		   !ring.GetByIndex(0, o) || o.frame_id != 4 || !ring.GetLatest(l) || l.frame_id != 8 || ring.GetByIndex(5, x) ||
		   ring.GetByIndex(-1, x)) {
			Cout() << "FAILED: eviction / indexing\n";
			return false;
		}
		if(!ring.FindByFrameId(6, x) || x.frame_id != 6 || ring.FindByFrameId(2, x) || !CheckFrame(x, W, H)) {
			Cout() << "FAILED: FindByFrameId\n";
			return false;
		}
		if(!ring.FindByPtsMs(240, x, false) || x.frame_id != 6 || ring.FindByPtsMs(250, x, false) ||
		   !ring.FindByPtsMs(250, x, true) || (x.frame_id != 6 && x.frame_id != 7) || !ring.FindByPtsMs(99999, x, true) || x.frame_id != 8) {
			Cout() << "FAILED: FindByPtsMs exact/nearest\n";
			return false;
		}
		ring.SetCapacity(3);
		if(ring.GetCount() != 3 || !ring.GetByIndex(0, o) || o.frame_id != 6 || !ring.GetLatest(l) || l.frame_id != 8) {
			Cout() << "FAILED: shrink keeps the newest frames\n";
			return false;
		}
		ring.SetCapacity(10);
		VsmFrame n9;
		MakeTestFrame(n9, 9, W, H);
		ring.Push(n9);
		if(ring.GetCount() != 4 || !ring.GetByIndex(0, o) || o.frame_id != 6 || !ring.GetLatest(l) || l.frame_id != 9) {
			Cout() << "FAILED: grow keeps order\n";
			return false;
		}
		ring.Clear();
		if(!ring.IsEmpty() || ring.GetLatest(x)) {
			Cout() << "FAILED: Clear\n";
			return false;
		}
		Cout() << "PASSED\n";
	}

	{
		Cout() << "[Ring 2] drop policies (DROP_OLDEST / DROP_NEWEST) and drop accounting... ";
		FrameRetentionRing r(3);
		for(uint32 i = 1; i <= 3; i++) { VsmFrame f; MakeTestFrame(f, i, W, H); r.Push(f); }
		VsmFrame t;
		r.GetByIndex(0, t);   // frame 1 is read, 2 and 3 stay unread
		VsmFrame f4; MakeTestFrame(f4, 4, W, H);
		r.Push(f4);   // evicts frame 1 (read)
		VsmFrame f5; MakeTestFrame(f5, 5, W, H);
		r.Push(f5);   // evicts frame 2 (unread)
		FrameRingStats st = r.GetStats();
		if(st.evicted != 2 || st.evicted_unread != 1 || st.pushed != 5 || st.rejected != 0) {
			Cout() << "FAILED: drop-oldest accounting " << st.ToString() << "\n";
			return false;
		}
		FrameRetentionRing q(2);
		q.SetDropPolicy(FrameRetentionRing::DROP_NEWEST);
		bool a = true;
		for(uint32 i = 1; i <= 4; i++) { VsmFrame f; MakeTestFrame(f, i, W, H); a = q.Push(f) && a; }
		VsmFrame o;
		q.GetByIndex(0, o);
		FrameRingStats qs = q.GetStats();
		if(a || o.frame_id != 1 || q.GetCount() != 2 || qs.rejected != 2 || qs.pushed != 2 || q.GetTotalDropped() != 2) {
			Cout() << "FAILED: drop-newest " << qs.ToString() << "\n";
			return false;
		}
		Cout() << "PASSED\n";
	}

	{
		Cout() << "[Ring 3] cursor readers: ordering, skipped-frame reporting, WaitNext timeout... ";
		FrameRetentionRing r(4);
		uint64 cur = 0;
		VsmFrame o;
		int64 sk = -1;
		if(r.ReadNext(cur, o, &sk) || sk != 0) { Cout() << "FAILED: empty ring read\n"; return false; }
		for(uint32 i = 1; i <= 3; i++) { VsmFrame f; MakeTestFrame(f, i, W, H); r.Push(f); }
		for(uint32 i = 1; i <= 3; i++)
			if(!r.ReadNext(cur, o, &sk) || o.frame_id != i || sk != 0) { Cout() << "FAILED: sequential read " << i << "\n"; return false; }
		if(r.ReadNext(cur, o, &sk)) { Cout() << "FAILED: nothing new but got a frame\n"; return false; }
		for(uint32 i = 4; i <= 12; i++) { VsmFrame f; MakeTestFrame(f, i, W, H); r.Push(f); }   // ring now holds 9..12
		if(!r.ReadNext(cur, o, &sk) || o.frame_id != 9 || sk != 5) {
			Cout() << "FAILED: slow reader must be told it skipped 5 frames (got id " << o.frame_id << ", skipped " << sk << ")\n";
			return false;
		}
		uint64 c2 = 0;
		if(!r.ReadLatest(c2, o, &sk) || o.frame_id != 12 || sk != 11 || r.ReadLatest(c2, o, &sk)) {
			Cout() << "FAILED: ReadLatest\n";
			return false;
		}
		int64 t0 = msecs();
		uint64 c3 = r.GetLatestSeq();
		if(r.WaitNext(c3, o, 120, &sk) || msecs() - t0 < 100) {
			Cout() << "FAILED: WaitNext must time out\n";
			return false;
		}
		Thread th;
		th.Run([&] { Sleep(60); VsmFrame f; MakeTestFrame(f, 13, W, H); r.Push(f); });
		t0 = msecs();
		bool got = r.WaitNext(c3, o, 2000, &sk);
		th.Wait();
		if(!got || o.frame_id != 13 || msecs() - t0 > 1000) {
			Cout() << "FAILED: WaitNext must wake on push\n";
			return false;
		}
		Cout() << "PASSED\n";
	}

	{
		Cout() << "[Ring 4] latency metrics (push interval, fps, read latency, age)... ";
		FrameRetentionRing r(30);
		for(uint32 i = 1; i <= 20; i++) {
			VsmFrame f;
			MakeTestFrame(f, i, W, H);
			r.Push(f);
			Sleep(20);
		}
		VsmFrame o;
		Sleep(40);
		r.GetByIndex(0, o);     // oldest frame has aged ~400+ ms
		FrameRingStats st = r.GetStats();
		// Sleeps never return early but may return late on a loaded machine (CI runners measured
		// 64 ms for Sleep(20)): lower bounds are tight, upper bounds generous.
		if(st.avg_push_interval_ms < 15 || st.avg_push_interval_ms > 250 || st.push_fps < 4 || st.push_fps > 70 ||
		   st.last_read_latency_ms < 350 || st.max_read_latency_ms < st.last_read_latency_ms || st.reads != 1 ||
		   st.latest_age_ms < 30 || st.latest_age_ms > 1500 || st.avg_read_latency_ms < 350) {
			Cout() << "FAILED: " << st.ToString() << "\n";
			return false;
		}
		Cout() << "PASSED (" << st.ToString() << ")\n";
	}

	{
		Cout() << "[Ring 5] thread-safety stress: 2 producers + 4 cursor readers + random-access readers... ";
		const int PROD = 2, PER = 3000, READERS = 4;
		FrameRetentionRing r(64);
		Atomic start_flag, done_producers, errors, total_seen[READERS], total_skipped[READERS];
		start_flag = 0; done_producers = 0; errors = 0;
		Atomic ids;   // global unique frame ids across producers
		ids = 0;
		for(int i = 0; i < READERS; i++) { total_seen[i] = 0; total_skipped[i] = 0; }
		Vector<One<Thread>> th;
		for(int p = 0; p < PROD; p++) {
			th.Add().Create();
			th.Top()->Run([&] {
				while(!start_flag) Sleep(1);
				for(int i = 0; i < PER; i++) {
					VsmFrame f;
					MakeTestFrame(f, (uint32)AtomicInc(ids), W, H);    // ids may arrive out of order (2 producers)
					r.PushSwap(f);
					if((i & 63) == 0) Sleep(0);
				}
				AtomicInc(done_producers);
			});
		}
		for(int k = 0; k < READERS; k++) {
			th.Add().Create();
			th.Top()->Run([&, k] {
				uint64 cur = 0;
				while(!start_flag) Sleep(1);
				for(;;) {
					VsmFrame f;
					int64 skipped = 0;
					bool ok = r.WaitNext(cur, f, 50, &skipped);
					if(ok) {
						if(!CheckFrame(f, W, H)) AtomicInc(errors);
						AtomicInc(total_seen[k]);
						total_skipped[k] += (int)skipped;
					}
					else if(done_producers >= PROD && cur >= r.GetLatestSeq())
						break;
				}
			});
		}
		th.Add().Create();
		th.Top()->Run([&] {          // random access + stats reader
			while(!start_flag) Sleep(1);
			while(done_producers < PROD) {
				VsmFrame f;
				if(r.GetLatest(f) && !CheckFrame(f, W, H)) AtomicInc(errors);
				if(r.GetByIndex(r.GetCount() / 2, f) && !CheckFrame(f, W, H)) AtomicInc(errors);
				if(r.FindByFrameId(1 + (uint32)Random(100), f) && !CheckFrame(f, W, H)) AtomicInc(errors);
				FrameRingStats st = r.GetStats();
				if(st.count > st.capacity || st.pushed < st.count) AtomicInc(errors);
			}
		});
		int64 t0 = msecs();
		start_flag = 1;
		for(int i = 0; i < th.GetCount(); i++) th[i]->Wait();
		int64 elapsed = msecs() - t0;
		FrameRingStats st = r.GetStats();
		bool ok = errors == 0 && st.pushed == PROD * PER && st.count == 64 && st.evicted == st.pushed - 64;
		for(int k = 0; k < READERS; k++) {
			// every pushed frame is either seen or accounted as skipped by each reader
			if((int64)total_seen[k] + (int64)total_skipped[k] != st.pushed) {
				Cout() << "\n  reader " << k << " seen=" << (int)total_seen[k] << " skipped=" << (int)total_skipped[k] << " pushed=" << (int)st.pushed;
				ok = false;
			}
		}
		if(!ok) {
			Cout() << "FAILED: errors=" << (int)errors << " " << st.ToString() << "\n";
			return false;
		}
		Cout() << "PASSED (" << st.pushed << " pushes in " << elapsed << " ms, readers saw "
		       << (int)total_seen[0] << "/" << (int)total_seen[1] << "/" << (int)total_seen[2] << "/" << (int)total_seen[3]
		       << ", torn reads 0)\n";
	}

	Cout() << "All FrameRetentionRing tests PASSED.\n";
	return true;
}

END_UPP_NAMESPACE
