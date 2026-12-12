#ifndef _VideoBase_RateControl_h_
#define _VideoBase_RateControl_h_

namespace Upp {

// PlaybackRateControl — Decouples and controls playback speed/pacing
class PlaybackRateControl {
public:
	PlaybackRateControl(double speed_factor = 1.0);

	void SetSpeedFactor(double factor);
	double GetSpeedFactor() const { return speed_factor_; }

	// Speed presets: 0.25x, 0.5x, 1.0x, 2.0x, 4.0x
	static int GetPresetCount() { return 5; }
	static double GetPreset(int i);
	int GetPresetIndex() const;                // -1 when speed is not exactly a preset
	bool SetPresetIndex(int i);
	bool StepPreset(int direction);            // +1 faster, -1 slower; false at the limit

	// Pause and frame-by-frame stepping
	void SetPaused(bool p) { paused_ = p; }
	bool IsPaused() const { return paused_; }
	void RequestStep(int frames = 1);          // pauses and queues frames to advance
	bool ConsumeStep();                        // true if a frame may be advanced now
	int GetPendingSteps() const { return pending_steps_; }

	int GetAdjustedIntervalMs(int native_interval_ms) const;
	int64 PacedTimestampDelta(int64 pts_delta_ms) const;

private:
	double speed_factor_ = 1.0;
	bool paused_ = false;
	int pending_steps_ = 0;
};

}

#endif
