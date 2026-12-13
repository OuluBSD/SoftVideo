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

bool PatternVideoSource::Grab(VideoSourceFrame& frame, VideoFrameStore& store)
{
	RenderTestPatternFrame(size_.cx, size_.cy, n_++, fps_, rgb_);
	frame.image = ImageFromRgb24(rgb_.Begin(), size_.cx, size_.cy);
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

VideoInputKind GetVideoInputKind(const String& path)
{
	if(path.StartsWith("lavfi:"))
		return VIDEO_INPUT_LAVFI;
	if(path.Find("://") > 0)
		return VIDEO_INPUT_URL;
	if(path.StartsWith("/dev/"))
		return VIDEO_INPUT_DEVICE;
	return VIDEO_INPUT_FILE;
}

String FileVideoSource::PickBackend(const VideoFileSourceConfig& cfg, String& error)
{
	bool lib = VsmVideoFileFrameSource::IsSupported();
	bool pipe = VideoFfmpegPipe::HasFfmpeg();
	VideoInputKind kind = GetVideoInputKind(cfg.path);
	if(cfg.backend == "libavcodec" || (cfg.backend.IsEmpty() && lib && kind == VIDEO_INPUT_FILE)) {
		if(!lib) {
			error = "libavcodec decoding is not built in (VideoCore without the FFMPEG flag)";
			return Null;
		}
		if(kind != VIDEO_INPUT_FILE) {
			error = "the libavcodec backend plays files only; use the ffmpeg backend for " + cfg.path;
			return Null;
		}
		return "libavcodec";
	}
	if(cfg.backend.GetCount() && cfg.backend != "ffmpeg") {
		error = "unknown video backend: " + cfg.backend;
		return Null;
	}
	if(!pipe) {
#ifdef PLATFORM_POSIX
		error = "video decoding needs the ffmpeg program in PATH (or a build with libavcodec)";
#else
		error = "video decoding needs libavcodec (build VideoCore with the FFMPEG flag)";
#endif
		return Null;
	}
	return "ffmpeg";
}

bool FileVideoSource::OpenPipe(int64 start_ms)
{
	String in;
	if(kind_ == VIDEO_INPUT_LAVFI)
		in = "-f lavfi -i " + VideoFfmpegPipe::ShellQuote(cfg_.path.Mid(6));
	else if(kind_ == VIDEO_INPUT_DEVICE) {
		Size sz = cfg_.size.cx > 0 && cfg_.size.cy > 0 ? cfg_.size : Size(640, 480);
		in << "-f v4l2 -framerate " << (cfg_.fps > 0 ? cfg_.fps : 30)
		   << " -video_size " << sz.cx << "x" << sz.cy << " -i " << VideoFfmpegPipe::ShellQuote(cfg_.path);
	}
	else if(kind_ == VIDEO_INPUT_URL)
		in = "-fflags nobuffer -i " + VideoFfmpegPipe::ShellQuote(cfg_.path);
	else
		in = "-i " + VideoFfmpegPipe::ShellQuote(cfg_.path);
	pipe_.Create();
	// Native size and rate (probed). lavfi specs carry their own size and rate.
	if(!pipe_->Open(in, 3, 0, 0, 0, start_ms)) {
		error_ = pipe_->GetLastError();
		pipe_.Clear();
		return false;
	}
	pipe_base_ms_ = start_ms;
	return true;
}

int FileVideoSource::GetFps() const
{
	if(use_pipe_)
		return pipe_ ? pipe_->GetFPS() : 0;
	return decoder_.GetFPS();
}

int64 FileVideoSource::GetPtsMs() const       { return use_pipe_ ? pipe_last_pts_ : decoder_.GetLastPtsMs(); }
int64 FileVideoSource::GetLoopCount() const   { return use_pipe_ ? pipe_loops_ : decoder_.GetLoopCount(); }
int64 FileVideoSource::GetDecodedCount() const { return use_pipe_ ? pipe_decoded_ : decoder_.GetDecodedFrameCount(); }

bool FileVideoSource::NextFrame(Image& img, String& error)
{
	if(!use_pipe_)
		return decoder_.NextFrame(img, error);
	if(!pipe_) {
		error = "video source is not open";
		return false;
	}
	if(!pipe_->ReadFrame(rgb_)) {
		String why = pipe_->GetLastError();
		if(kind_ != VIDEO_INPUT_FILE || !cfg_.loop) {
			error = why.IsEmpty() ? String("video source ended") : why;
			return false;
		}
		// Loop: restart from the beginning.
		if(pipe_->GetFrameIndex() == 0 || !OpenPipe(0)) {
			error = why.IsEmpty() ? String("no frames in video file") : why;
			return false;
		}
		pipe_loops_++;
		if(!pipe_->ReadFrame(rgb_)) {
			error = pipe_->GetLastError();
			return false;
		}
	}
	int fps = pipe_->GetFPS() > 0 ? pipe_->GetFPS() : 30;
	pipe_last_pts_ = pipe_base_ms_ + (pipe_->GetFrameIndex() - 1) * 1000 / fps;
	pipe_decoded_++;
	img = ImageFromRgb24(rgb_.Begin(), pipe_->GetWidth(), pipe_->GetHeight());
	return true;
}

void FileVideoSource::Close()
{
	pipe_.Clear();
	decoder_.Close();
}

bool FileVideoSource::Open()
{
	String derr;
	kind_ = GetVideoInputKind(cfg_.path);
	String backend = PickBackend(cfg_, derr);
	if(backend.IsEmpty()) {
		error_ = "Failed to open video source: " + derr;
		return false;
	}
	use_pipe_ = backend == "ffmpeg";
	pipe_loops_ = pipe_decoded_ = 0;
	pipe_last_pts_ = -1;
	if(use_pipe_) {
		if(kind_ == VIDEO_INPUT_FILE && !FileExists(cfg_.path)) {
			error_ = "Failed to open video source: video file not found: " + cfg_.path;
			return false;
		}
		if(!OpenPipe(cfg_.start_ms_set ? cfg_.start_ms : 0)) {
			error_ = "Failed to open video source: " + error_;
			return false;
		}
	}
	else {
		decoder_.SetLooping(cfg_.loop);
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
	}
	advance_period_ = advance_count_ = 1;
	if(cfg_.speed < 1.0)
		advance_period_ = max(1, (int)(1.0 / cfg_.speed + 0.5));
	else
		advance_count_ = max(1, (int)(cfg_.speed + 0.5));
	iter_ = 0;
	info_.Clear();
	info_ << "video_source_opened backend=" << backend << " file=" << cfg_.path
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
			ok = NextFrame(frame.image, derr);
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
	frame.pts_ms = GetPtsMs();
	frame.loop = GetLoopCount();
	return true;
}

String FileVideoSource::GetDebugLine(double encode_ms, uint32 latest_id) const
{
	String s;
	s << "debug video advance=" << (advanced_ ? 1 : 0)
	  << " decode_ms=" << Format("%.2f", decode_ms_)
	  << " encode_ms=" << Format("%.2f", encode_ms)
	  << " loops=" << GetLoopCount()
	  << " frames_decoded=" << GetDecodedCount()
	  << " pts_s=" << Format("%.3f", GetPtsMs() / 1000.0)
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
