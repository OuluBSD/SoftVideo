// VideoLiveCheck: LiveStreamServer self test.
//   VideoLiveCheck          protocol unit tests (AMF, RTMP chunks, FLV, hubs, tokens); no tools needed
//   VideoLiveCheck --e2e    also the end-to-end tests: ffmpeg encodes, ffprobe/curl/mpv/ffplay play
//                           (each player check is skipped when the tool is missing)

#include <VideoLive/VideoLive.h>

using namespace Upp;

CONSOLE_APP_MAIN
{
	bool e2e = false;
	for(const String& a : CommandLine())
		if(a == "--e2e") e2e = true;
	bool ok = LiveStreamServer::RunSelfTest(e2e);
	Cout() << (ok ? "ALL VideoLiveCheck checks passed\n" : "VideoLiveCheck FAILED\n");
	SetExitCode(ok ? 0 : 1);
}
