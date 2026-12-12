#ifndef _VideoBase_FfmpegPipe_h_
#define _VideoBase_FfmpegPipe_h_

namespace Upp {

// VideoFfmpegPipe — Real frame decoding / capture through an ffmpeg child process
// (raw video on a pipe). Used for files, v4l2 devices and lavfi test sources. POSIX only.
class VideoFfmpegPipe {
public:
	VideoFfmpegPipe() {}
	~VideoFfmpegPipe() { Close(); }

	static String ShellQuote(const String& s);
	static bool HasFfmpeg();
	// input_args example: "-i '/path/video.mp4'". Probes size/fps when out_w/out_h are 0.
	bool Open(const String& input_args, int channels, int out_w, int out_h, int out_fps, int64 start_ms = 0);
	void Close();
	bool IsOpen() const { return fp_ != nullptr; }
	bool IsEof() const { return eof_; }
	bool ReadFrame(Vector<byte>& out);         // blocking, exact frame size; false at EOF/error
	int GetWidth() const { return width_; }
	int GetHeight() const { return height_; }
	int GetChannels() const { return channels_; }
	int GetFPS() const { return fps_; }
	int64 GetFrameIndex() const { return frame_index_; }  // frames returned since Open
	String GetLastError() const { return last_error_; }

	static bool Probe(const String& input_args, int& w, int& h, int& fps);

private:
	void* fp_ = nullptr;
	int width_ = 0, height_ = 0, channels_ = 3, fps_ = 30;
	int64 frame_index_ = 0;
	bool eof_ = false;
	bool have_pending_ = false;
	Vector<byte> pending_;
	String err_file_;
	String last_error_;
};

}

#endif
