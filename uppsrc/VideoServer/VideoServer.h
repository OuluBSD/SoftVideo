#ifndef _VideoServer_VideoServer_h_
#define _VideoServer_VideoServer_h_

#include <Core/Core.h>
#include <Draw/Draw.h>
#include <VideoCore/VideoCore.h>
#include <VideoServerCore/VideoServerCore.h>
#include <VideoLive/VideoLive.h>

namespace Upp {

struct LiveModeConfig {
	LiveStreamConfig live;
	int    duration_s = 0;        // 0 = until stopped
	int    fallback_fps = 25;     // for sources without a native rate
	double speed = 1.0;           // initial playback speed (control: speed, preset)
	bool   exit_with_parent = false;
	String source_desc;           // "source:arg", reported by the control hook
};

// --live: frames from the source into a FrameRetentionRing, served by LiveStreamServer.
int  RunLiveMode(VideoSource& source, const LiveModeConfig& cfg);
void CloseInheritedDescriptors();

}

#endif
