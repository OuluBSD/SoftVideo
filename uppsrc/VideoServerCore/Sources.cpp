#include "VideoServerCore.h"
#include <plugin/jpg/jpg.h>

namespace Upp {

bool RedVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	if(yuv_) {
		const int w = 1920, h = 1080;
		Buffer<byte> yuyv(w * h * 2);
		byte* d = ~yuyv;
		for(int i = 0; i < w * h; i += 2) {
			*d++ = 82;  // Y for red
			*d++ = 90;  // U
			*d++ = 82;  // Y
			*d++ = 240; // V
		}
		frame.payload = VideoServerYuvPacket(w, h, ~yuyv, w * h * 2);
	}
	else
		frame.image = MakeRedImage(1920, 1080, false);
	return true;
}

bool ImageVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	frame.image = StreamRaster::LoadFileAny(path_);
	if(frame.image.IsEmpty()) {
		error_ = "Failed to load image source: " + path_;
		return false;
	}
	return true;
}

bool ImageDirVideoSource::Open()
{
	index_ = 0;
	if(!CollectImageFiles(dir_, files_)) {
		error_ = "No image files found in --image-dir: " + dir_;
		return false;
	}
	return true;
}

bool ImageDirVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	if(files_.IsEmpty()) {
		error_ = "No image files available in source frame list";
		return false;
	}
	const String& p = files_[index_ % files_.GetCount()];
	index_++;
	frame.image = StreamRaster::LoadFileAny(p);
	if(frame.image.IsEmpty()) {
		error_ = "Failed to load image source from --image-dir: " + p;
		return false;
	}
	return true;
}

bool ScreenVideoSource::Open()
{
	if(!grabber_.Open(has_rect_, rect_)) {
		error_ = grabber_.GetLastError();
		return false;
	}
	return true;
}

String ScreenVideoSource::GetOpenInfo() const
{
	Rect r = grabber_.GetRect();
	String s;
	s << "Screen capture rect: " << r.left << "," << r.top << " " << r.GetWidth() << "x" << r.GetHeight();
	return s;
}

bool ScreenVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	frame.image = grabber_.Grab();
	if(frame.image.IsEmpty()) {
#ifdef PLATFORM_WIN32
		error_ = "Failed to capture Windows screen frame";
#else
		error_ = "Failed to capture X11 screen frame";
#endif
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// FileVideoSource
//
// --speed decouples content advance rate from --fps serving cadence:
// speed < 1.0 -> decode-advance only once every advance_period_ serving
// iterations (other iterations re-serve the same already-encoded frame, no id
// bump); speed >= 1.0 -> decode-advance advance_count_ times per serving
// iteration (fast-forward). speed == 1.0 gives one decode per iteration.

bool FileVideoSource::Open()
{
	String derr;
	decoder_.SetLooping(true);
	if(!decoder_.Open(cfg_.path)) {
		error_ = "Failed to open video source: " + decoder_.GetLastError();
		return false;
	}
	if(cfg_.start_ms_set && !decoder_.SeekMs(cfg_.start_ms)) {
		error_ = "Failed to seek video source: " + decoder_.GetLastError();
		return false;
	}
	if(cfg_.start_ms_set) {
		Image seek_frame;
		if(!ReadVideoFrameAtOrAfter(decoder_, cfg_.start_ms, seek_frame, derr)) {
			error_ = "Failed to advance video source to requested start: " + derr;
			return false;
		}
	}
	advance_period_ = advance_count_ = 1;
	if(cfg_.speed < 1.0)
		advance_period_ = max(1, (int)(1.0 / cfg_.speed + 0.5));
	else
		advance_count_ = max(1, (int)(cfg_.speed + 0.5));
	iter_ = 0;
	info_.Clear();
	info_ << "video_source_opened backend=libavcodec file=" << cfg_.path
	      << " requested_start_ms=" << (cfg_.start_ms_set ? AsString(cfg_.start_ms) : String("default"))
	      << " speed=" << cfg_.speed
	      << " advance_period=" << advance_period_
	      << " advance_count=" << advance_count_;
	return true;
}

bool FileVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	decode_ms_ = 0;
	bool pull = store.IsVideoPull();
	advanced_ = pull ? (iter_++ == 0 || store.TakeVideoPullPermit())
	                 : (iter_++ % advance_period_) == 0;
	if(pull && advanced_) {
		uint32 latest = store.GetLatestId();
		LOG("video-pull consume latest_id=" << latest);
		store.VideoPullTrace("consume latest_id=" + AsString(latest));
	}
	if(advanced_) {
		String derr;
		TimeStop decode_ts;
		bool ok = true;
		for(int k = 0; k < advance_count_ && ok; k++)
			ok = decoder_.NextFrame(frame.image, derr);
		decode_ms_ = decode_ts.Elapsed() / 1000.0;
		if(!ok) {
			error_ = "Failed to decode video frame: " + derr;
			return false;
		}
		held_ = frame.image;
		frame.timecode = true;
	}
	else {
		// Held iteration (--speed < 1.0 or pull mode without a grant): re-serve
		// nothing new and leave the frame id unchanged; clients read an
		// unchanged id as "nothing new yet".
		frame.image = held_;
		frame.held = true;
	}
	frame.pts_ms = decoder_.GetLastPtsMs();
	frame.loop = decoder_.GetLoopCount();
	return true;
}

String FileVideoSource::GetDebugLine(double encode_ms, uint32 latest_id) const
{
	String s;
	s << "debug video advance=" << (advanced_ ? 1 : 0)
	  << " decode_ms=" << Format("%.2f", decode_ms_)
	  << " encode_ms=" << Format("%.2f", encode_ms)
	  << " loops=" << decoder_.GetLoopCount()
	  << " frames_decoded=" << decoder_.GetDecodedFrameCount()
	  << " pts_s=" << Format("%.3f", decoder_.LastPtsSeconds())
	  << " id=" << latest_id;
	return s;
}

// ---------------------------------------------------------------------------
// VideoCapturePump

bool VideoCapturePump::Step(VideoSource& source, VideoFrameStore& store, const VideoPumpConfig& cfg)
{
	VideoSourceFrame f;
	if(!source.Grab(f, store))
		return false;
	double encode_ms = 0.0;
	if(!f.held && f.payload.IsEmpty() && !f.image.IsEmpty()) {
		TimeStop encode_ts;
		if(!cfg.no_touch && f.image.GetSize() != Size(1920, 1080))
			f.image = Rescale(f.image, 1920, 1080);
		if(f.timecode)
			DrawVideoTimecode(f.image, f.pts_ms);
		f.payload = JPGEncoder().Quality(100).SaveString(f.image);
		encode_ms = encode_ts.Elapsed() / 1000.0;
	}
	if(!f.held && !f.payload.IsEmpty())
		store.Publish(f.payload, f.pts_ms, f.loop);
	if(cfg.debug) {
		String line = source.GetDebugLine(encode_ms, store.GetLatestId());
		if(!line.IsEmpty())
			Cout() << line << "\n";
	}
	return true;
}

void VideoCapturePump::Start(VideoSource& source, VideoFrameStore& store, const VideoPumpConfig& cfg)
{
	thread_.Run([this, &source, &store, cfg] { Run(source, store, cfg); });
}

void VideoCapturePump::Run(VideoSource& source, VideoFrameStore& store, VideoPumpConfig cfg)
{
	if(!source.Open()) {
		Cerr() << source.GetLastError() << "\n";
		store.SetRunning(false);
		return;
	}
	String info = source.GetOpenInfo();
	if(!info.IsEmpty())
		Cout() << info << "\n";

	int interval = 1000 / (cfg.fps > 0 ? cfg.fps : 10);
	TimeStop ts;
	TimeStop stats_ts;
	int64 last_frames = 0;
	int64 last_bytes = 0;
	while(store.IsRunning()) {
		if(!Step(source, store, cfg)) {
			Cerr() << source.GetLastError() << "\n";
			store.SetRunning(false);
			break;
		}
		if(cfg.stats && stats_ts.Elapsed() >= 1000000) {
			int64 frames = store.GetPublishedFrames();
			int64 bytes = store.GetPublishedBytes();
			int64 df = frames - last_frames;
			int64 db = bytes - last_bytes;
			double avg = df > 0 ? (double)db / (double)df : 0.0;
			Cout() << "stats fps=" << df << " payload_avg=" << (int)avg << "B total_frames=" << frames << "\n";
			last_frames = frames;
			last_bytes = bytes;
			stats_ts.Reset();
		}
		int elapsed = (int)ts.Elapsed();
		if(elapsed < interval) Sleep(interval - elapsed);
		else Sleep(1);
		ts.Reset();
	}
	source.Close();
}

}
