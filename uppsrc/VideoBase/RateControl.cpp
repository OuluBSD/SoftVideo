#include "VideoBase.h"

namespace Upp {

PlaybackRateControl::PlaybackRateControl(double speed_factor)
	: speed_factor_(speed_factor > 0.0 ? speed_factor : 1.0)
{
}

void PlaybackRateControl::SetSpeedFactor(double factor)
{
	speed_factor_ = (factor > 0.0) ? factor : 1.0;
}

int PlaybackRateControl::GetAdjustedIntervalMs(int native_interval_ms) const
{
	if(native_interval_ms <= 0) native_interval_ms = 33;
	int adj = (int)(native_interval_ms / speed_factor_);
	return adj > 1 ? adj : 1;
}

int64 PlaybackRateControl::PacedTimestampDelta(int64 pts_delta_ms) const
{
	if(pts_delta_ms <= 0) return 0;
	return (int64)(pts_delta_ms / speed_factor_);
}

double PlaybackRateControl::GetPreset(int i)
{
	static const double presets[] = { 0.25, 0.5, 1.0, 2.0, 4.0 };
	if(i < 0) i = 0;
	if(i > 4) i = 4;
	return presets[i];
}

int PlaybackRateControl::GetPresetIndex() const
{
	for(int i = 0; i < GetPresetCount(); i++)
		if(fabs(speed_factor_ - GetPreset(i)) < 1e-9)
			return i;
	return -1;
}

bool PlaybackRateControl::SetPresetIndex(int i)
{
	if(i < 0 || i >= GetPresetCount()) return false;
	speed_factor_ = GetPreset(i);
	return true;
}

bool PlaybackRateControl::StepPreset(int direction)
{
	int idx = GetPresetIndex();
	if(idx < 0) {
		// Not on a preset: move to the nearest preset in the requested direction.
		if(direction > 0) {
			for(int i = 0; i < GetPresetCount(); i++)
				if(GetPreset(i) > speed_factor_) { speed_factor_ = GetPreset(i); return true; }
		}
		else {
			for(int i = GetPresetCount() - 1; i >= 0; i--)
				if(GetPreset(i) < speed_factor_) { speed_factor_ = GetPreset(i); return true; }
		}
		return false;
	}
	return SetPresetIndex(idx + (direction > 0 ? 1 : -1));
}

void PlaybackRateControl::RequestStep(int frames)
{
	if(frames <= 0) return;
	paused_ = true;
	pending_steps_ += frames;
}

bool PlaybackRateControl::ConsumeStep()
{
	if(!paused_) return true;
	if(pending_steps_ > 0) {
		pending_steps_--;
		return true;
	}
	return false;
}
}
