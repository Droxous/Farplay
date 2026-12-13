// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "pacing.h"

#include <algorithm>

namespace fp {

namespace {

// --- Sound ---

// The queue level is judged by its lowest point over this much sound
constexpr int kAudioWindowMs = 500;
// More than this above the cushion and the queue is played off faster
constexpr int kSpeedUpAboveMs = 25;
constexpr int kSpeedUpDoneAboveMs = 8;
// Less than this below the cushion and playback is slowed to let it grow back
constexpr int kSlowDownBelowMs = 15;
constexpr int kSlowDownDoneBelowMs = 5;
// More than this above the cushion can't be caught up with gently: it is dropped
constexpr int kDropAboveMs = 130;
// Speed changes this small can't be heard as a change of pitch
constexpr float kMaxSpeedUp = 0.03f;
constexpr float kMinSpeedUp = 0.005f;
constexpr float kSlowDown = 0.015f;
// Running dry again within this time means the cushion is too small for this network
constexpr int kRepeatUnderrunMs = 30000;
constexpr int kCushionStepUpMs = 20;
constexpr int kCushionStepDownMs = 10;
// A cushion that was enlarged shrinks again after this long without trouble...
constexpr int kCushionCalmMs = 60000;
// ...unless shrinking it is what made the sound run dry: then it waits longer each time
constexpr int kLoweringFailedMs = 30000;
constexpr int kCushionCalmMaxMs = 600000;

// --- Picture ---

// A wait of at least this share of a refresh means the display was still busy with the picture before
constexpr double kWaitShare = 0.3;
constexpr double kWaitFloorMs = 4.0;
// The waiting state coming back this soon after a picture was left out means leaving it out didn't help
constexpr uint64_t kSkipDidNotHoldMs = 3000;

} // namespace

void AudioPacer::reset()
{
	*this = AudioPacer();
}

void AudioPacer::start_window()
{
	window_low_ms_ = -1;
	window_ms_ = 0;
}

AudioPacer::Step AudioPacer::push(int queued_ms, int block_ms)
{
	Step step;
	if(queued_ms < 0)
		queued_ms = 0;
	if(block_ms < 0)
		block_ms = 0;

	if(queued_ms > cushion_ms_ + kDropAboveMs)
	{
		// A long stall followed by everything at once. Playing it all would leave the sound
		// far behind the picture, so the old part goes.
		step.clear = true;
		clears_++;
		queued_ms = 0;
		primed_ = false;
	}

	if(queued_ms == 0)
	{
		if(primed_)
		{
			underruns_++;
			bool lowering_failed = since_lowered_ms_ >= 0 && since_lowered_ms_ < kLoweringFailedMs;
			if(lowering_failed)
				calm_needed_ms_ = std::min<int64_t>(calm_needed_ms_ * 2, kCushionCalmMaxMs);
			if((lowering_failed || since_underrun_ms_ < kRepeatUnderrunMs) && cushion_ms_ < kCushionMaxMs)
			{
				cushion_ms_ = std::min(cushion_ms_ + kCushionStepUpMs, kCushionMaxMs);
				since_cushion_change_ms_ = 0;
			}
			since_lowered_ms_ = -1;
			since_underrun_ms_ = 0;
		}
		// Nothing is playing: a moment of quiet first, so the blocks that follow have a
		// cushion behind them instead of each one being played the instant it arrives
		primed_ = true;
		step.silence_ms = cushion_ms_;
		ratio_ = 1.0f;
		start_window();
		step.ratio = ratio_;
		since_underrun_ms_ += block_ms;
		since_cushion_change_ms_ += block_ms;
		return step;
	}

	since_underrun_ms_ += block_ms;
	since_cushion_change_ms_ += block_ms;
	if(since_lowered_ms_ >= 0)
	{
		since_lowered_ms_ += block_ms;
		if(since_lowered_ms_ >= kLoweringFailedMs)
		{
			// The smaller cushion is enough
			since_lowered_ms_ = -1;
			calm_needed_ms_ = kCushionCalmMs;
		}
	}
	if(cushion_ms_ > kCushionMinMs && since_cushion_change_ms_ >= calm_needed_ms_ && since_underrun_ms_ >= calm_needed_ms_)
	{
		cushion_ms_ = std::max(cushion_ms_ - kCushionStepDownMs, kCushionMinMs);
		since_cushion_change_ms_ = 0;
		since_lowered_ms_ = 0;
	}

	if(window_low_ms_ < 0 || queued_ms < window_low_ms_)
		window_low_ms_ = queued_ms;
	window_ms_ += block_ms;
	if(window_ms_ >= kAudioWindowMs)
	{
		int above = window_low_ms_ - cushion_ms_;
		if(above > kSpeedUpAboveMs || (ratio_ > 1.0f && above > kSpeedUpDoneAboveMs))
		{
			// The further behind, the faster: 30 ms too much is played off in about four seconds
			float extra = (float)above / 4000.0f;
			ratio_ = 1.0f + std::clamp(extra, kMinSpeedUp, kMaxSpeedUp);
		}
		else if(above < -kSlowDownBelowMs || (ratio_ < 1.0f && above < -kSlowDownDoneBelowMs))
			// Twice as much when the cushion is nearly used up
			ratio_ = 1.0f - (above * 4 < -cushion_ms_ * 3 ? 2.0f * kSlowDown : kSlowDown);
		else
			ratio_ = 1.0f;
		start_window();
	}
	step.ratio = ratio_;
	return step;
}

void FramePacer::set_refresh_rate(double hz)
{
	if(hz < 20.0 || hz > 1000.0)
		hz = 60.0;
	period_ms_ = 1000.0 / hz;
}

void FramePacer::reset()
{
	double period = period_ms_;
	*this = FramePacer();
	period_ms_ = period;
}

void FramePacer::shown(double wait_ms, uint64_t now_ms)
{
	double threshold = std::max(kWaitFloorMs, period_ms_ * kWaitShare);
	if(wait_ms >= threshold)
	{
		if(level_ == 0)
			streak_start_ms_ = now_ms;
		level_++;
	}
	else
		// Quick pictures among slow ones don't end the state, mostly quick ones do
		level_ = std::max(0, level_ - 2);

	if(level_ < kTriggerLevel || skip_pending_)
		return;
	if(skipped_once_ && now_ms - last_skip_ms_ < interval_ms_)
	{
		level_ = kTriggerLevel; // stays armed without growing forever
		return;
	}
	if(skipped_once_ && streak_start_ms_ - last_skip_ms_ < kSkipDidNotHoldMs)
		interval_ms_ = std::min(interval_ms_ * 2, kMaxIntervalMs);
	else
		interval_ms_ = kBaseIntervalMs;
	skip_pending_ = true;
	skipped_once_ = true;
	last_skip_ms_ = now_ms;
	level_ = 0;
	skips_++;
}

bool FramePacer::take_skip()
{
	bool skip = skip_pending_;
	skip_pending_ = false;
	return skip;
}

} // namespace fp
