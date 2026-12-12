#include <Core/Core.h>
#include <Draw/Draw.h>
#include <VideoCore/VideoCore.h>

using namespace Upp;

static void Require(bool ok, const String& what)
{
	if(ok)
		return;
	Cout() << "FAIL: " << what << "\n";
	Exit(1);
}

CONSOLE_APP_MAIN
{
	StdLogSetup(LOG_COUT | LOG_FILE);
	Cout() << "========================================\n";
	Cout() << "Running VideoCheck Unit & Lifecycle Tests\n";
	Cout() << "========================================\n\n";

	// 1. Test VsmImageBuffer
	Cout() << "[1] Testing VsmImageBuffer allocation and manipulation...\n";
	{
		VsmImageBuffer buf;
		buf.Create(64, 48, 4);
		ASSERT(buf.width == 64);
		ASSERT(buf.height == 48);
		ASSERT(buf.channels == 4);
		ASSERT(buf.pixels.GetCount() == 64 * 48 * 4);
		ASSERT(!buf.IsEmpty());

		buf.Set(10, 20, 128, 0);
		buf.Set(10, 20, 200, 1);
		buf.Set(10, 20, 255, 2);
		buf.Set(10, 20, 255, 3);
		ASSERT(buf.Get(10, 20, 0) == 128);
		ASSERT(buf.Get(10, 20, 1) == 200);
		ASSERT(buf.Get(10, 20, 2) == 255);
		ASSERT(buf.Get(10, 20, 3) == 255);

		// Test serialization
		String temp_file = AppendFileName(GetTempPath(), "test_image.vsm");
		bool saved = buf.Save(temp_file);
		ASSERT(saved);

		VsmImageBuffer loaded;
		bool loaded_ok = loaded.Load(temp_file);
		ASSERT(loaded_ok);
		ASSERT(loaded.width == 64);
		ASSERT(loaded.height == 48);
		ASSERT(loaded.channels == 4);
		ASSERT(loaded.Get(10, 20, 0) == 128);
		ASSERT(loaded.Get(10, 20, 1) == 200);
		DeleteFile(temp_file);

		// Test synthetic helpers
		VsmImageBuffer solid = VsmImageBuffer::MakeSolid(32, 32, 42, 1);
		ASSERT(solid.Get(16, 16) == 42);

		VsmImageBuffer grad = VsmImageBuffer::MakeGradient(100, 10);
		ASSERT(grad.Get(0, 5) == 0);
		ASSERT(grad.Get(99, 5) == 255);

		VsmImageBuffer check = VsmImageBuffer::MakeCheckerboard(64, 64, 8);
		ASSERT(check.Get(0, 0) == 255);
		ASSERT(check.Get(8, 0) == 0);

		Cout() << "PASS: VsmImageBuffer verified\n";
	}

	// 2. Test VsmVideoServerFrameSource
	Cout() << "[2] Testing VsmVideoServerFrameSource interface...\n";
	{
		VsmVideoServerFrameSource source;
		ASSERT(!source.IsReady());
		ASSERT(source.GetWidth() == 0);
		ASSERT(source.GetHeight() == 0);
		ASSERT(source.GetFPS() == 0);

		source.SetConnectTimeoutMs(100);
		source.SetSocketTimeoutMs(100);
		source.SetWaitTimeoutMs(100);

		// Connecting to non-existent endpoint fails gracefully without hang or crash
		bool opened = source.Open("127.0.0.1:65530");
		ASSERT(!opened);
		ASSERT(!source.GetLastError().IsEmpty());
		source.Close();

		Cout() << "PASS: VsmVideoServerFrameSource verified\n";
	}

	// 3. Test VsmVideoFileFrameSource
	Cout() << "[3] Testing VsmVideoFileFrameSource fallback...\n";
	{
		VsmVideoFileFrameSource file_source;
		bool open_invalid = file_source.Open("nonexistent_video_file.mp4");
		ASSERT(!open_invalid);
		ASSERT(!file_source.GetSourceInfo().IsEmpty());
		file_source.Close();

		Cout() << "PASS: VsmVideoFileFrameSource verified\n";
	}

	// 4. FrameRetentionRing (multi-threaded stress test)
	Cout() << "[4] Testing FrameRetentionRing...\n";
	Require(FrameRetentionRing::RunSelfTest(), "FrameRetentionRing self test");
	Cout() << "PASS: FrameRetentionRing verified\n";

	// 5. PlaybackRateControl
	Cout() << "[5] Testing PlaybackRateControl...\n";
	{
		PlaybackRateControl rate(1.0);
		Require(rate.GetAdjustedIntervalMs(40) == 40 && rate.PacedTimestampDelta(100) == 100, "1.0x");
		rate.SetSpeedFactor(2.0);
		Require(rate.GetAdjustedIntervalMs(40) == 20 && rate.PacedTimestampDelta(100) == 50, "2.0x");
		rate.SetSpeedFactor(0.5);
		Require(rate.GetAdjustedIntervalMs(40) == 80 && rate.PacedTimestampDelta(100) == 200, "0.5x");
		rate.SetSpeedFactor(0.25);
		Require(rate.GetAdjustedIntervalMs(40) == 160 && rate.PacedTimestampDelta(100) == 400, "0.25x");
		rate.SetSpeedFactor(4.0);
		Require(rate.GetAdjustedIntervalMs(40) == 10 && rate.PacedTimestampDelta(100) == 25, "4.0x");
		Require(PlaybackRateControl::GetPresetCount() == 5 && rate.GetPresetIndex() == 4 && !rate.StepPreset(+1),
		        "preset index / upper limit");
		Require(rate.StepPreset(-1) && rate.GetSpeedFactor() == 2.0 && rate.SetPresetIndex(0) &&
		        rate.GetSpeedFactor() == 0.25 && !rate.StepPreset(-1), "preset stepping");
		rate.SetSpeedFactor(1.5);
		Require(rate.GetPresetIndex() == -1 && rate.StepPreset(+1) && rate.GetSpeedFactor() == 2.0, "off-preset snap");
		rate.SetSpeedFactor(-3.0);
		Require(rate.GetSpeedFactor() == 1.0, "invalid speed falls back to 1.0");
		PlaybackRateControl st;
		Require(st.ConsumeStep(), "running control allows frames");
		st.RequestStep(2);
		Require(st.IsPaused() && st.GetPendingSteps() == 2 && st.ConsumeStep() && st.ConsumeStep() && !st.ConsumeStep(),
		        "frame stepping");
		st.SetPaused(false);
		Require(st.ConsumeStep(), "resume");
		Cout() << "PASS: PlaybackRateControl verified\n";
	}

	// 6. VideoFfmpegPipe (needs ffmpeg and ffprobe in PATH; skipped without them)
	Cout() << "[6] Testing VideoFfmpegPipe...\n";
	if(!VideoFfmpegPipe::HasFfmpeg()) {
		VideoFfmpegPipe p;
		Require(!p.Open("-f lavfi -i testsrc", 3, 32, 24, 10) && !p.GetLastError().IsEmpty(), "fails cleanly without ffmpeg");
		Cout() << "SKIP: ffmpeg not found\n";
	}
	else {
		VideoFfmpegPipe p;
		Require(p.Open("-f lavfi -i testsrc=size=320x240:rate=25 -t 1", 3, 160, 120, 25), "open lavfi: " + p.GetLastError());
		Require(p.GetWidth() == 160 && p.GetHeight() == 120 && p.GetChannels() == 3, "scaled geometry");
		Vector<byte> f;
		int n = 0;
		while(p.ReadFrame(f)) {
			Require(f.GetCount() == 160 * 120 * 3, "frame size");
			n++;
		}
		Require(p.IsEof() && n == 25 && p.GetFrameIndex() == 25, Format("25 frames then EOF (got %d)", n));
		int w = 0, h = 0, fps = 0;
		Require(VideoFfmpegPipe::Probe("-f lavfi -i testsrc=size=64x48:rate=15", w, h, fps) && w == 64 && h == 48 && fps == 15,
		        "probe");
		VideoFfmpegPipe bad;
		Require(!bad.Open("-i " + VideoFfmpegPipe::ShellQuote("no such file.mp4"), 3, 0, 0, 0) &&
		        !bad.GetLastError().IsEmpty(), "missing file reports an error");
		Require(VideoFfmpegPipe::ShellQuote("it's") == "'it'\\''s'", "shell quoting");
		Cout() << "PASS: VideoFfmpegPipe verified\n";
	}

	Cout() << "\n========================================\n";
	Cout() << "ALL VideoCheck TESTS PASSED SUCCESSFULLY!\n";
	Cout() << "========================================\n";
	SetExitCode(0);
}
