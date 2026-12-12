#include "VideoServerCore.h"

namespace Upp {

VideoFrameStore::VideoFrameStore()
	: running_(false), stat_frames_(0), stat_bytes_(0), video_pull_mode_(false), video_pull_permit_(false)
{
}

void VideoFrameStore::SetReviewRetention(int retention_ms, int64 memory_limit_bytes)
{
	Mutex::Lock __(mutex_);
	review_retention_ms_ = retention_ms;
	review_memory_limit_bytes_ = memory_limit_bytes;
}

void VideoFrameStore::SetVideoPull(bool on, const String& trace_path)
{
	Mutex::Lock __(mutex_);
	video_pull_mode_.store(on, std::memory_order_relaxed);
	video_pull_permit_.store(false, std::memory_order_relaxed);
	video_pull_last_permitted_id_ = 0;
	video_pull_trace_path_ = trace_path;
}

void VideoFrameStore::VideoPullTrace(const String& text)
{
	if(video_pull_trace_path_.IsEmpty())
		return;
	Mutex::Lock __(video_pull_trace_mutex_);
	FileAppend out(video_pull_trace_path_);
	out.Put(text + "\n");
}

void VideoFrameStore::EvictReviewFramesLocked(int64 now_ms)
{
	while(!review_frames_.IsEmpty()
	      && (now_ms - review_frames_[0].published_ms > review_retention_ms_
	          || review_bytes_ > review_memory_limit_bytes_)) {
		review_bytes_ -= review_frames_[0].jpeg.GetCount();
		review_frames_.Remove(0);
	}
}

void VideoFrameStore::RetainReviewFrameLocked(uint32 id, int64 video_timestamp_ms, int64 video_loop,
                                              const String& jpeg, int64 now_ms)
{
	if(video_timestamp_ms < 0 || review_retention_ms_ <= 0 || review_memory_limit_bytes_ <= 0)
		return;
	VideoRetainedFrame& retained = review_frames_.Add();
	retained.id = id; retained.video_timestamp_ms = video_timestamp_ms;
	retained.video_loop = video_loop; retained.published_ms = now_ms; retained.jpeg = jpeg;
	review_bytes_ += jpeg.GetCount();
	EvictReviewFramesLocked(now_ms);
}

void VideoFrameStore::FindReviewFramesLocked(int64 target_pts_ms, int64 target_loop, int64 range_ms,
                                             int max_count, Vector<VideoRetainedFrame>& out)
{
	out.Clear();
	Vector<int> order;
	for(int i = 0; i < review_frames_.GetCount(); i++) {
		const VideoRetainedFrame& frame = review_frames_[i];
		if(target_loop >= 0 && frame.video_loop != target_loop)
			continue;
		int64 delta = abs(frame.video_timestamp_ms - target_pts_ms);
		if(range_ms > 0 && delta > range_ms)
			continue;
		int at = 0;
		while(at < order.GetCount()) {
			const VideoRetainedFrame& other = review_frames_[order[at]];
			if(delta < abs(other.video_timestamp_ms - target_pts_ms)) break;
			at++;
		}
		order.Insert(at, i);
	}
	for(int i = 0; i < min(max_count, order.GetCount()); i++)
		out.Add(review_frames_[order[i]]);
}

uint32 VideoFrameStore::Publish(const String& payload, int64 video_timestamp_ms, int64 video_loop)
{
	uint32 id;
	{
		Mutex::Lock __(mutex_);
		latest_jpeg_ = payload;
		id = ++latest_id_;
		latest_video_timestamp_ms_ = video_timestamp_ms;
		latest_video_loop_ = video_loop;
		if(video_pull_mode_.load(std::memory_order_relaxed)) {
			LOG("video-pull publish id=" << latest_id_ << " pts=" << latest_video_timestamp_ms_);
			VideoPullTrace("publish id=" + AsString(latest_id_) + " pts=" + AsString(latest_video_timestamp_ms_));
		}
		RetainReviewFrameLocked(latest_id_, latest_video_timestamp_ms_, latest_video_loop_, latest_jpeg_, msecs());
	}
	stat_frames_.fetch_add(1, std::memory_order_relaxed);
	stat_bytes_.fetch_add(payload.GetCount(), std::memory_order_relaxed);
	return id;
}

uint32 VideoFrameStore::GetLatestId() const
{
	Mutex::Lock __(mutex_);
	return latest_id_;
}

uint32 VideoFrameStore::GetLatest(uint32 last_id, String& data, int64& video_timestamp_ms, int64& video_loop)
{
	Mutex::Lock __(mutex_);
	uint32 id = latest_id_;
	if(id > last_id) data = latest_jpeg_;
	video_timestamp_ms = latest_video_timestamp_ms_;
	video_loop = latest_video_loop_;
	if(video_pull_mode_.load(std::memory_order_relaxed) && id == last_id
	   && video_pull_last_permitted_id_ != id) {
		video_pull_last_permitted_id_ = id;
		video_pull_permit_.store(true, std::memory_order_relaxed);
		LOG("video-pull grant id=" << id << " requested=" << last_id);
		VideoPullTrace("grant id=" + AsString(id) + " requested=" + AsString(last_id));
	}
	return id;
}

void VideoFrameStore::FindReview(int64 target_pts_ms, int64 target_loop, int64 range_ms, int max_count,
                                 Vector<VideoRetainedFrame>& out)
{
	Mutex::Lock __(mutex_);
	EvictReviewFramesLocked(msecs());
	FindReviewFramesLocked(target_pts_ms, target_loop, range_ms, max_count, out);
}

void VideoFrameStore::RetainForTest(uint32 id, int64 pts_ms, int64 loop, const String& jpeg, int64 now_ms)
{
	Mutex::Lock __(mutex_);
	RetainReviewFrameLocked(id, pts_ms, loop, jpeg, now_ms);
}

void VideoFrameStore::FindForTest(int64 pts_ms, int64 loop, int64 range_ms, int max_count,
                                  Vector<VideoRetainedFrame>& out)
{
	Mutex::Lock __(mutex_);
	FindReviewFramesLocked(pts_ms, loop, range_ms, max_count, out);
}

void VideoFrameStore::EvictForTest(int64 now_ms)
{
	Mutex::Lock __(mutex_);
	EvictReviewFramesLocked(now_ms);
}

bool VideoFrameStore::IsReviewEmpty() const
{
	Mutex::Lock __(mutex_);
	return review_frames_.IsEmpty() && review_bytes_ == 0;
}

bool VideoFrameStoreSelfTest()
{
	VideoFrameStore store;
	store.SetReviewRetention(100, 20);
	store.RetainForTest(1, 1000, 0, "aaaa", 1000);
	store.RetainForTest(2, 1030, 0, "bbbb", 1030);
	store.RetainForTest(3, 1060, 1, "cccc", 1060);
	Vector<VideoRetainedFrame> nearest;
	store.FindForTest(1025, 0, 50, 2, nearest);
	bool nearest_ok = nearest.GetCount() == 2 && nearest[0].id == 2 && nearest[1].id == 1;
	store.EvictForTest(1201);
	return nearest_ok && store.IsReviewEmpty();
}

// ---------------------------------------------------------------------------

bool VideoFrameServer::Listen(int port)
{
	port_ = port;
	error_.Clear();
	if(!listener_.Listen(port, 5)) {
		error_ = listener_.GetErrorDesc();
		return false;
	}
	listener_.Timeout(200);
	return true;
}

void VideoFrameServer::Run(VideoFrameStore& store)
{
	while(store.IsRunning()) {
		TcpSocket *ns = new TcpSocket;
		ns->Timeout(200);
		if(ns->Accept(listener_)) Thread().Run([ns, &store] { ServeClient(ns, store); });
		else {
			delete ns;
			if(!store.IsRunning())
				break;
			if(listener_.IsError()) {
				error_ = listener_.GetErrorDesc();
				Cerr() << "Listener error: " << error_ << "\n";
				break;
			}
		}
		Sleep(10);
	}
	store.SetRunning(false);
}

void VideoFrameServer::ServeClient(TcpSocket* s_ptr, VideoFrameStore& store)
{
	One<TcpSocket> client(s_ptr);
	const int client_idle_timeout_ms = 60000;
	Cout() << "Client connected from " << client->GetPeerAddr() << "\n";
	bool v2 = false;
	bool v3 = false;
	while(store.IsRunning() && client->IsOpen() && !client->IsError() && !client->IsEof()) {
		uint32 last_id = 0;
		if (client->Timeout(client_idle_timeout_ms).GetAll(&last_id, 4)) {
			if(last_id == VIDEO_SERVER_V2_REQUEST_MAGIC) {
				uint32 requested_version = 0;
				if(!client->Timeout(5000).GetAll(&requested_version, 4))
					break;
				uint32 reply_magic = VIDEO_SERVER_V2_REPLY_MAGIC;
				uint32 reply_version = requested_version == VIDEO_SERVER_V2_VERSION
				                     ? VIDEO_SERVER_V2_VERSION : 0;
				if(!client->Timeout(5000).Put(&reply_magic, 4) ||
				   !client->Timeout(5000).Put(&reply_version, 4))
					break;
				v2 = reply_version == VIDEO_SERVER_V2_VERSION;
				continue;
			}
			if(last_id == VIDEO_SERVER_V3_REQUEST_MAGIC) {
				uint32 requested_version = 0;
				if(!client->Timeout(5000).GetAll(&requested_version, 4))
					break;
				uint32 reply_magic = VIDEO_SERVER_V3_REPLY_MAGIC;
				uint32 reply_version = requested_version == VIDEO_SERVER_V3_VERSION
				                     ? VIDEO_SERVER_V3_VERSION : 0;
				if(!client->Timeout(5000).PutAll(&reply_magic, 4) ||
				   !client->Timeout(5000).PutAll(&reply_version, 4))
					break;
				v3 = reply_version == VIDEO_SERVER_V3_VERSION;
				continue;
			}
			if(last_id == VIDEO_SERVER_V3_REVIEW_MAGIC && v3) {
				int64 target_pts = -1, target_loop = -1, range_ms = 0;
				uint32 max_count = 0;
				if(!client->Timeout(5000).GetAll(&target_pts, 8)
				   || !client->Timeout(5000).GetAll(&target_loop, 8)
				   || !client->Timeout(5000).GetAll(&range_ms, 8)
				   || !client->Timeout(5000).GetAll(&max_count, 4))
					break;
				Vector<VideoRetainedFrame> frames;
				store.FindReview(target_pts, target_loop, max((int64)0, range_ms),
				                 minmax((int)max_count, 1, 16), frames);
				uint32 reply = VIDEO_SERVER_V3_REVIEW_MAGIC;
				uint32 count = (uint32)frames.GetCount();
				if(!client->Timeout(5000).PutAll(&reply, 4)
				   || !client->Timeout(5000).PutAll(&count, 4))
					break;
				bool sent = true;
				for(const VideoRetainedFrame& frame : frames) {
					uint32 size = (uint32)frame.jpeg.GetCount();
					sent = sent && client->Timeout(5000).PutAll(&frame.id, 4)
					            && client->Timeout(5000).PutAll(&size, 4)
					            && client->Timeout(5000).PutAll(&frame.video_timestamp_ms, 8)
					            && client->Timeout(5000).PutAll(&frame.video_loop, 8)
					            && client->Timeout(5000).PutAll(~frame.jpeg, (int)size);
				}
				if(!sent)
					break;
				continue;
			}
			String data;
			int64 video_timestamp_ms, video_loop;
			uint32 id = store.GetLatest(last_id, data, video_timestamp_ms, video_loop);
			uint32 sz = (uint32)data.GetCount();
			bool header_ok = client->Timeout(5000).Put(&id, 4) && client->Timeout(5000).Put(&sz, 4);
			if(v2)
				header_ok = header_ok && client->Timeout(5000).Put(&video_timestamp_ms, 8)
				            && client->Timeout(5000).Put(&video_loop, 8);
			if (header_ok) {
				if (sz > 0) client->Put(data);
			}
		} else if (client->IsError() || client->IsEof()) break;
	}
	Cout() << "Client disconnected.\n";
}

}
