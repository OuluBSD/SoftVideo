#include "VideoBase.h"

// The pipe runs ffmpeg through popen and a POSIX shell. On other platforms it
// compiles, HasFfmpeg() is false and Open() reports "not supported".

namespace Upp {

#ifdef PLATFORM_POSIX

String VideoFfmpegPipe::ShellQuote(const String& s)
{
	String r = "'";
	for(int i = 0; i < s.GetCount(); i++) {
		if(s[i] == '\'') r << "'\\''";
		else r.Cat(s[i]);
	}
	r << "'";
	return r;
}

bool VideoFfmpegPipe::HasFfmpeg()
{
	return system("ffmpeg -version >/dev/null 2>&1") == 0;
}

bool VideoFfmpegPipe::Probe(const String& input_args, int& w, int& h, int& fps)
{
	String cmd = "ffprobe -v error -select_streams v:0 -show_entries stream=width,height,avg_frame_rate -of default=nw=1 " +
	             input_args + " 2>/dev/null";
	FILE *f = popen(cmd, "r");
	if(!f) return false;
	String out;
	char buf[256];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0) out.Cat(buf, (int)n);
	pclose(f);
	w = h = 0;
	fps = 0;
	Vector<String> lines = Split(out, '\n');
	for(int i = 0; i < lines.GetCount(); i++) {
		String l = TrimBoth(lines[i]);
		if(l.StartsWith("width=")) w = StrInt(l.Mid(6));
		else if(l.StartsWith("height=")) h = StrInt(l.Mid(7));
		else if(l.StartsWith("avg_frame_rate=")) {
			String r = l.Mid(15);
			int sl = r.Find('/');
			double num = sl >= 0 ? StrDbl(r.Left(sl)) : StrDbl(r);
			double den = sl >= 0 ? StrDbl(r.Mid(sl + 1)) : 1.0;
			if(den > 0 && num > 0) fps = (int)(num / den + 0.5);
		}
	}
	if(fps <= 0) fps = 30;
	return w > 0 && h > 0;
}

bool VideoFfmpegPipe::Open(const String& input_args, int channels, int out_w, int out_h, int out_fps, int64 start_ms)
{
	Close();
	last_error_.Clear();
	if(channels != 3 && channels != 4) {
		last_error_ = "channels must be 3 (rgb24) or 4 (rgba)";
		return false;
	}
	channels_ = channels;
	int pw = 0, ph = 0, pf = 0;
	if(out_w <= 0 || out_h <= 0 || out_fps <= 0) {
		if(!Probe(input_args, pw, ph, pf)) {
			last_error_ = "ffprobe could not read video stream info (missing file/ffprobe?)";
			return false;
		}
	}
	width_ = out_w > 0 ? out_w : pw;
	height_ = out_h > 0 ? out_h : ph;
	fps_ = out_fps > 0 ? out_fps : pf;

	err_file_ = GetTempFileName("vsmff");
	String ss;
	if(start_ms > 0)
		ss = Format("-ss %d.%03d ", (int)(start_ms / 1000), (int)(start_ms % 1000));
	String cmd = "ffmpeg -nostdin -v error " + ss + input_args;
	if(out_w > 0 && out_h > 0)
		cmd << " -vf scale=" << out_w << ":" << out_h;
	cmd << " -pix_fmt " << (channels == 4 ? "rgba" : "rgb24") << " -f rawvideo - 2>" << ShellQuote(err_file_);
	FILE *f = popen(cmd, "r");
	if(!f) {
		last_error_ = "popen(ffmpeg) failed";
		return false;
	}
	fp_ = f;
	eof_ = false;
	frame_index_ = 0;
	// Read the first frame now so that failures (missing/busy device, bad file) are reported by Open().
	have_pending_ = false;
	Vector<byte> first;
	if(!ReadFrame(first)) {
		String err = LoadFile(err_file_);
		last_error_ = err.IsEmpty() ? String("no frames produced by ffmpeg") : TrimBoth(err);
		Close();
		return false;
	}
	pending_ = pick(first);
	have_pending_ = true;
	frame_index_ = 0;
	return true;
}

void VideoFfmpegPipe::Close()
{
	if(fp_) {
		pclose((FILE *)fp_);
		fp_ = nullptr;
	}
	if(!err_file_.IsEmpty()) {
		FileDelete(err_file_);
		err_file_.Clear();
	}
	have_pending_ = false;
	pending_.Clear();
}

bool VideoFfmpegPipe::ReadFrame(Vector<byte>& out)
{
	if(have_pending_) {
		out = pick(pending_);
		have_pending_ = false;
		frame_index_++;
		return true;
	}
	if(!fp_ || eof_) return false;
	size_t sz = (size_t)width_ * height_ * channels_;
	out.SetCount((int)sz);
	size_t got = fread(out.Begin(), 1, sz, (FILE *)fp_);
	if(got != sz) {
		eof_ = true;
		out.Clear();
		return false;
	}
	frame_index_++;
	return true;
}


#else

String VideoFfmpegPipe::ShellQuote(const String& s) { return "\"" + s + "\""; }
bool   VideoFfmpegPipe::HasFfmpeg() { return false; }
bool   VideoFfmpegPipe::Probe(const String&, int& w, int& h, int& fps) { w = h = fps = 0; return false; }

bool VideoFfmpegPipe::Open(const String&, int, int, int, int, int64)
{
	last_error_ = "VideoFfmpegPipe: not supported on this platform";
	return false;
}

void VideoFfmpegPipe::Close() {}
bool VideoFfmpegPipe::ReadFrame(Vector<byte>&) { return false; }

#endif

}
