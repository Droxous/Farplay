// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "pacing.h"

#include <algorithm>
#include <cmath>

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

// Held up for at least this share of a refresh beyond the work a picture needs: it would
// have made an earlier refresh had the app been free
constexpr double kHeldShare = 0.1;
constexpr double kHeldFloorMs = 2.0;
// A wait of at least this share of a refresh may mean the display was still busy with the picture before
constexpr double kWaitShare = 0.3;
constexpr double kWaitFloorMs = 4.0;
// The least work is taken over this many pictures and as many before them (5 to 10 minutes
// at 60 a second): longer than any time the pacer waits before leaving a picture out, so
// that pictures being held up all that time can't pass for work
constexpr int kWorkStretch = 18000;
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

AudioPacer::Step AudioPacer::push(int queued_ms, int block_ms, int late_ms)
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
		late_ms = 0;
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
		// cushion behind them instead of each one being played the instant it arrives. What was
		// due while this one was late comes right behind it, and is a part of that cushion. Not
		// after a long pause: then nothing was due, or so much comes that it is dropped anyway.
		if(late_ms > cushion_ms_ + kDropAboveMs)
			late_ms = 0;
		primed_ = true;
		step.silence_ms = std::max(cushion_ms_ - std::max(late_ms, 0), kCushionMinMs);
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

bool FramePacer::Watch::step(bool seen, uint64_t now_ms, uint64_t max_interval_ms)
{
	if(seen)
	{
		if(level == 0 && skipped_once && now_ms - last_skip_ms < kSkipDidNotHoldMs)
			back_soon = true;
		level++;
	}
	else
		// Quick pictures among slow ones don't end the state, mostly quick ones do
		level = std::max(0, level - 2);

	if(level < kTriggerLevel)
		return false;
	if(skipped_once && now_ms - last_skip_ms < interval_ms)
	{
		level = kTriggerLevel; // stays armed without growing forever
		return false;
	}
	if(skipped_once && back_soon)
		interval_ms = std::min(interval_ms * 2, max_interval_ms);
	else
		interval_ms = kBaseIntervalMs;
	skipped_once = true;
	back_soon = false;
	last_skip_ms = now_ms;
	level = 0;
	return true;
}

void FramePacer::shown(double held_ms, double work_ms, double wait_ms, uint64_t now_ms)
{
	if(!(work_ms >= 0))
		work_ms = 0;
	if(work_low_ < 0 || work_ms < work_low_)
		work_low_ = work_ms;
	if(++work_count_ >= kWorkStretch)
	{
		work_low_before_ = work_low_;
		work_low_ = -1;
		work_count_ = 0;
	}
	double least = work_low_ < 0 ? work_low_before_ : work_low_before_ < 0 ? work_low_ : std::min(work_low_, work_low_before_);
	bool held = held_ms >= std::max(least, 0.0) + std::max(kHeldFloorMs, period_ms_ * kHeldShare);
	bool waited = wait_ms >= std::max(kWaitFloorMs, period_ms_ * kWaitShare);
	bool skip = held_.step(held, now_ms, kMaxIntervalMs);
	// One picture left out is enough for both
	if(wait_.step(waited, now_ms, kMaxWaitIntervalMs))
		skip = true;
	if(!skip || skip_pending_)
		return;
	held_.level = wait_.level = 0;
	skip_pending_ = true;
	skips_++;
}

bool FramePacer::take_skip()
{
	bool skip = skip_pending_;
	skip_pending_ = false;
	return skip;
}

void DisplayTurn::set_refresh_rate(double hz)
{
	if(hz < 20.0 || hz > 1000.0)
		hz = 60.0;
	period_ms_ = 1000.0 / hz;
}

void DisplayTurn::reset()
{
	double period = period_ms_;
	*this = DisplayTurn();
	period_ms_ = period;
}

void DisplayTurn::handed_over(double begin_ms, double end_ms)
{
	const double took = end_ms - begin_ms;
	const bool was_free = waited_ && begin_ms > room_ms_ + kLeadMs + 2.0;
	const bool was_aimed = waited_ && !was_free && begin_ms >= room_ms_ - 0.5;
	waited_ = false;
	if(took > kBlockedMs)
	{
		if(was_free && took > 2.0)
			always_waits_ = std::min(always_waits_ + 4, 40);
		// Longer than a refresh is something else, such as a window nobody can see
		known_ = took < period_ms_ * 1.25;
		refresh_ms_ = learned_ms_ = end_ms;
	}
	else
	{
		if(was_free)
			always_waits_ = std::max(always_waits_ - 1, 0);
		// There was room already: the refresh is earlier than thought
		if(was_aimed)
			refresh_ms_ -= 0.25;
		// Without anything to learn from, the time of the refresh drifts away
		if(end_ms - learned_ms_ > 3000.0)
			known_ = false;
	}
	if(!known_)
		return;
	// The picture handed over just now has its turn at the next refresh
	const double refreshes = std::floor((end_ms - refresh_ms_) / period_ms_ + 0.02) + 1.0;
	room_ms_ = refresh_ms_ + refreshes * period_ms_ - kLeadMs;
	waited_ = true;
}

double DisplayTurn::wait_ms(double now_ms) const
{
	if(!waited_ || always_waits_ >= 12)
		return 0;
	return std::clamp(room_ms_ - now_ms, 0.0, period_ms_);
}

void PictureReserve::set(int least, int most, uint64_t calm_ms)
{
	least = std::max(least, 1);
	most = std::max(most, least);
	if(least == least_ && most == most_ && calm_ms == calm_ms_)
		return;
	*this = PictureReserve();
	least_ = limit_ = least;
	most_ = most;
	calm_ms_ = calm_ms;
}

int PictureReserve::arrived(int waiting, uint64_t now_ms)
{
	if(now_ms - watch_since_ms_ > kWatchMs)
	{
		watch_since_ms_ = now_ms;
		overflows_ = 0;
	}
	if(waiting >= limit_)
		last_full_ms_ = now_ms;
	if(waiting <= limit_)
	{
		// The room added earlier is no longer used
		if(limit_ > least_ && now_ms - last_full_ms_ > kGiveBackMs)
			limit_--;
		return 0;
	}
	// Pictures that come at once are one hold-up, however many they are
	if(!last_overflow_ms_ || now_ms - last_overflow_ms_ > 100)
	{
		if(++overflows_ >= kTooMany && limit_ < most_)
		{
			limit_++;
			overflows_ = 0;
			watch_since_ms_ = now_ms;
		}
	}
	last_overflow_ms_ = now_ms;
	return std::max(waiting - limit_, 0);
}

int PictureReserve::taking(int waiting, uint64_t now_ms)
{
	// Running low shows that the reserve is needed as it is
	if(waiting <= 1 || !last_low_ms_)
	{
		if(waiting > 0)
			last_low_ms_ = now_ms;
		return 0;
	}
	if(now_ms - last_low_ms_ <= calm_ms_)
		return 0;
	last_low_ms_ = now_ms;
	return 1;
}

void PicturePace::set(double fps)
{
	if(fps == fps_)
		return;
	fps_ = fps;
	interval_ms_ = fps > 0 ? 1000.0 / fps * kFaster : 0;
	due_ms_ = 0;
}

void PicturePace::taken(double now_ms)
{
	// Late pictures start the clock anew. The small lateness of the app itself doesn't, or
	// the pictures would get slower than the stream.
	if(due_ms_ <= 0 || now_ms > due_ms_ + interval_ms_ * kTolerance || now_ms < due_ms_ - interval_ms_)
		due_ms_ = now_ms;
	due_ms_ += interval_ms_;
}

double PicturePace::wait_ms(double now_ms) const
{
	if(interval_ms_ <= 0 || due_ms_ <= 0)
		return 0;
	return std::clamp(due_ms_ - now_ms, 0.0, interval_ms_);
}

} // namespace fp
