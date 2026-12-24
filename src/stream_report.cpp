// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "stream_report.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace fp {

namespace {

constexpr double kBinMs = 0.25;
// One line per second for six hours; a longer stream keeps counting in the last line
constexpr size_t kMaxRows = 6 * 3600;
// Shorter than this and the numbers say little
constexpr double kMinSeconds = 10.0;
constexpr uint64_t kMinPictures = 300;
// No picture for this long is a pause rather than a late picture
constexpr float kPauseMs = 1000.0f;
// This many pictures lost within a second is a dropout (the app's "Unstable connection")
constexpr uint32_t kDropoutPictures = 3;

std::string fmt(const char *format, ...)
{
	char buf[512];
	va_list args;
	va_start(args, format);
	vsnprintf(buf, sizeof(buf), format, args);
	va_end(args);
	return buf;
}

std::string length_text(double seconds)
{
	int total = (int)(seconds + 0.5);
	if(total >= 3600)
		return fmt("%d h %d min", total / 3600, total / 60 % 60);
	if(total >= 60)
		return fmt("%d min %d s", total / 60, total % 60);
	return fmt("%d s", total);
}

std::string times(uint64_t n)
{
	return n == 1 ? "once" : fmt("%llu times", (unsigned long long)n);
}

// The same at the start of a sentence
std::string Times(uint64_t n)
{
	return n == 1 ? "Once" : times(n);
}

std::string spread_line(const char *name, const StreamReport::Summary::Spread &s)
{
	return fmt("  %-22s %7.1f / %7.1f / %7.1f / %7.1f\n", name, s.typical, s.p95, s.p99, s.worst);
}

} // namespace

void StreamReport::Histogram::add(double ms)
{
	if(!(ms >= 0)) // also catches a value that is not a number
		ms = 0;
	if(bins.empty())
		bins.assign(kBins, 0);
	int bin = ms < kBins * kBinMs ? (int)(ms / kBinMs) : kBins - 1;
	bins[(size_t)std::min(bin, kBins - 1)]++;
	count++;
	sum += ms;
	worst = std::max(worst, ms);
}

double StreamReport::Histogram::percentile(double share) const
{
	if(!count)
		return 0;
	uint64_t wanted = (uint64_t)std::ceil(share * (double)count);
	wanted = std::max<uint64_t>(wanted, 1);
	uint64_t seen = 0;
	for(int i = 0; i < kBins; i++)
	{
		seen += bins[(size_t)i];
		if(seen >= wanted)
			// The middle of the step, but never more than the largest value there was
			return std::min((i + 0.5) * kBinMs, worst);
	}
	return worst;
}

StreamReport::Summary::Spread StreamReport::Histogram::spread() const
{
	Summary::Spread s;
	s.typical = percentile(0.5);
	s.p95 = percentile(0.95);
	s.p99 = percentile(0.99);
	s.worst = worst;
	return s;
}

void StreamReport::begin(const Setup &setup, uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	started_ = true;
	setup_ = setup;
	begin_ns_ = now_ns;
	end_ns_ = 0;
	last_arrival_ns_ = 0;
	rows_.clear();
	notes_.clear();
	moments_.assign(256, Moment());
	newest_moment_ = now_ns / kMomentNs;
	last_shown_ns_ = 0;
	router_ = Histogram();
	router_asked_ = 0;
	gap_ = shown_gap_ = decode_ = app_wait_ = draw_ = display_wait_ = in_app_ = audio_queue_ = Histogram();
	arrived_ = shown_ = bytes_ = missing_ = 0;
	numbered_ = false;
	last_reading_ = Reading();
	has_reading_ = false;
	ping_sum_ = ping_worst_ = loss_sum_ = loss_worst_ = 0;
	readings_ = 0;
	audio_speed_low_ = audio_speed_high_ = 1.0;
	audio_low_ms_ = -1;
	audio_high_ms_ = 0;
}

void StreamReport::set_device(const Device &device)
{
	std::lock_guard<std::mutex> lock(mutex_);
	device_ = device;
}

bool StreamReport::started() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return started_;
}

StreamReport::Row &StreamReport::row_at(uint64_t now_ns)
{
	size_t index = now_ns > begin_ns_ ? (size_t)((now_ns - begin_ns_) / 1000000000ull) : 0;
	index = std::min(index, kMaxRows - 1);
	if(rows_.size() <= index)
		rows_.resize(index + 1);
	return rows_[index];
}

void StreamReport::remember_moment(uint64_t now_ns, float gap_ms, int missing)
{
	const uint64_t index = now_ns / kMomentNs, size = moments_.size();
	if(!size || index + size <= newest_moment_)
		return;
	for(uint64_t i = std::max(newest_moment_ + 1, index >= size ? index - size + 1 : 0); i <= index; i++)
		moments_[i % size] = Moment{0, 0};
	newest_moment_ = std::max(newest_moment_, index);
	// A long wait belongs to all the moments it went on for
	const uint64_t first = std::max(last_arrival_ns_ ? last_arrival_ns_ / kMomentNs + 1 : index, index >= size ? index - size + 1 : 0);
	for(uint64_t i = std::min(first, index); i <= index; i++)
		moments_[i % size].gap_ms = std::max(moments_[i % size].gap_ms, gap_ms);
	if(missing > 0)
		moments_[index % size].missing += (uint32_t)missing;
}

std::vector<StreamReport::Moment> StreamReport::recent(size_t count, uint64_t now_ns) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<Moment> out(std::min(count, moments_.size()));
	const uint64_t newest = now_ns / kMomentNs, began = begin_ns_ / kMomentNs, size = moments_.size();
	const float waiting = last_arrival_ns_ && now_ns > last_arrival_ns_ ? (float)((double)(now_ns - last_arrival_ns_) / 1e6) : 0;
	for(size_t i = 0; i < out.size(); i++)
	{
		const uint64_t back = out.size() - 1 - i;
		if(!started_ || newest < back || newest - back < began)
			continue;
		const uint64_t index = newest - back;
		if(index <= newest_moment_ && index + size > newest_moment_)
			out[i] = moments_[index % size];
		out[i].gap_ms = std::max(out[i].gap_ms, 0.0f);
		// Still waiting for the next one
		if(last_arrival_ns_ && index > last_arrival_ns_ / kMomentNs)
			out[i].gap_ms = std::max(out[i].gap_ms, waiting);
	}
	return out;
}

StreamReport::Setup StreamReport::setup() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return setup_;
}

void StreamReport::arrived(uint64_t now_ns, size_t bytes, int missing)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	Row &row = row_at(now_ns);
	row.arrived++;
	row.bytes += (uint32_t)std::min<size_t>(bytes, 0x7fffffff);
	arrived_++;
	bytes_ += bytes;
	if(missing >= 0)
	{
		numbered_ = true;
		missing_ += (uint64_t)missing;
		row.missing += (uint32_t)missing;
	}
	const bool follows = last_arrival_ns_ && now_ns >= last_arrival_ns_;
	remember_moment(now_ns, follows ? (float)((double)(now_ns - last_arrival_ns_) / 1e6) : 0.0f, missing);
	if(follows)
	{
		double gap = (double)(now_ns - last_arrival_ns_) / 1e6;
		gap_.add(gap);
		row.gap_max = std::max(row.gap_max, (float)gap);
		// Sound that hasn't come back yet has a gap as well
		if(gap >= kPauseMs && last_sound_ns_ && now_ns > last_sound_ns_)
			row.sound_gap_max = std::max(row.sound_gap_max, (float)((double)(now_ns - last_sound_ns_) / 1e6));
	}
	last_arrival_ns_ = now_ns;
}

void StreamReport::sound_arrived(uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	if(last_sound_ns_ && now_ns > last_sound_ns_)
	{
		Row &row = row_at(now_ns);
		row.sound_gap_max = std::max(row.sound_gap_max, (float)((double)(now_ns - last_sound_ns_) / 1e6));
	}
	last_sound_ns_ = now_ns;
}

void StreamReport::shown(const Picture &p)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	double app_wait = p.taken_ns > p.decoded_ns ? (double)(p.taken_ns - p.decoded_ns) / 1e6 : 0;
	double in_app = p.shown_ns > p.arrival_ns ? (double)(p.shown_ns - p.arrival_ns) / 1e6 : 0;
	// What is left of the time since the app took the picture, without the wait for the display
	double draw = p.shown_ns > p.taken_ns ? (double)(p.shown_ns - p.taken_ns) / 1e6 - std::max(p.display_wait_ms, 0.0) : 0;
	draw = std::max(draw, 0.0);
	if(last_shown_ns_ && p.shown_ns > last_shown_ns_)
		shown_gap_.add((double)(p.shown_ns - last_shown_ns_) / 1e6);
	last_shown_ns_ = p.shown_ns;
	decode_.add(p.decode_ms);
	app_wait_.add(app_wait);
	draw_.add(draw);
	display_wait_.add(p.display_wait_ms);
	in_app_.add(in_app);
	shown_++;
	Row &row = row_at(p.shown_ns);
	row.shown++;
	row.decode_sum += (float)p.decode_ms;
	row.decode_max = std::max(row.decode_max, (float)p.decode_ms);
	row.app_wait_max = std::max(row.app_wait_max, (float)app_wait);
	row.draw_max = std::max(row.draw_max, (float)draw);
	row.display_wait_max = std::max(row.display_wait_max, (float)p.display_wait_ms);
	row.in_app_sum += (float)in_app;
	row.in_app_max = std::max(row.in_app_max, (float)in_app);
}

void StreamReport::reading(const Reading &r, uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	auto since = [](uint64_t now, uint64_t before) { return (uint32_t)(now > before ? now - before : 0); };
	Row &row = row_at(now_ns);
	row.lost += since(r.lost_total, last_reading_.lost_total);
	row.replaced += since(r.replaced_total, last_reading_.replaced_total);
	row.skipped += since(r.skipped_total, last_reading_.skipped_total);
	row.errors += since(r.decode_errors_total, last_reading_.decode_errors_total);
	row.audio_dry += since(r.audio_dry_total, last_reading_.audio_dry_total);
	row.audio_dropped += since(r.audio_dropped_total, last_reading_.audio_dropped_total);
	row.ping = (float)r.ping_ms;
	row.loss = (float)r.loss;
	row.audio_ms = r.audio_queue_ms;
	row.audio_speed = (float)r.audio_speed;
	row.has_reading = true;

	last_reading_ = r;
	has_reading_ = true;
	readings_++;
	ping_sum_ += r.ping_ms;
	ping_worst_ = std::max(ping_worst_, r.ping_ms);
	loss_sum_ += r.loss;
	loss_worst_ = std::max(loss_worst_, r.loss);
	audio_queue_.add(r.audio_queue_ms);
	audio_low_ms_ = audio_low_ms_ < 0 ? r.audio_queue_ms : std::min(audio_low_ms_, r.audio_queue_ms);
	audio_high_ms_ = std::max(audio_high_ms_, r.audio_queue_ms);
	audio_speed_low_ = std::min(audio_speed_low_, r.audio_speed);
	audio_speed_high_ = std::max(audio_speed_high_, r.audio_speed);
}

void StreamReport::router_answered(const std::vector<float> &ms, bool wifi, uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_ || ms.empty())
		return;
	wifi_ = wifi;
	Row &row = row_at(now_ns);
	for(float took : ms)
	{
		// The probe gives up after 300 ms
		const float counted = took < 0 ? 300.0f : took;
		router_asked_++;
		router_.add(counted);
		row.router_max = std::max(row.router_max, counted);
		row.router_slowest = std::max(row.router_slowest, took);
	}
}

void StreamReport::set_weak_link(const std::string &text)
{
	std::lock_guard<std::mutex> lock(mutex_);
	weak_link_ = text;
}

void StreamReport::note(const std::string &text, uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_ || notes_.size() >= 2000)
		return;
	row_at(now_ns);
	notes_.emplace_back(rows_.size() - 1, text);
}

void StreamReport::end(uint64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(started_ && !end_ns_)
		end_ns_ = std::max(now_ns, begin_ns_ + 1);
}

StreamReport::Summary StreamReport::summary() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return summary_locked();
}

StreamReport::Summary StreamReport::summary_locked() const
{
	Summary s;
	if(!started_)
		return s;
	uint64_t until = end_ns_;
	if(!until)
		until = begin_ns_ + (uint64_t)rows_.size() * 1000000000ull;
	s.seconds = (double)(until - begin_ns_) / 1e9;
	s.arrived = arrived_;
	s.shown = shown_;
	s.lost = last_reading_.lost_total;
	if(numbered_)
		s.missing = (int64_t)missing_;
	s.replaced = last_reading_.replaced_total;
	s.skipped = last_reading_.skipped_total;
	s.decode_errors = last_reading_.decode_errors_total;
	s.gap = gap_.spread();
	s.decode = decode_.spread();
	s.shown_gap = shown_gap_.spread();
	s.router = router_.spread();
	s.router_asked = router_asked_;
	{
		// Far more than a hold-up is a pause: the console changing screens, say
		const float shows = std::max(60.0f, 2500.0f / (float)std::max(setup_.fps, 1));
		int flowing = 0, held = 0;
		for(const Row &row : rows_)
		{
			if((int)row.arrived < setup_.fps / 3 || row.gap_max > 250)
				continue;
			flowing++;
			if(row.gap_max > shows)
				held++;
		}
		s.held_up_share = flowing ? (double)held / flowing : 0;
	}
	for(const Row &row : rows_)
	{
		// Three pictures' time is a hold-up; far more than that is a pause
		if(row.router_slowest < 0 || row.gap_max < 3000.0 / std::max(setup_.fps, 1) || row.gap_max > 250)
			continue;
		s.held_up_seconds++;
		if(row.router_slowest > s.router.typical + 12.0)
			s.held_up_with_router++;
	}
	s.app_wait = app_wait_.spread();
	s.display_wait = display_wait_.spread();
	s.in_app = in_app_.spread();
	if(readings_)
	{
		s.ping_avg = ping_sum_ / (double)readings_;
		s.loss_avg = loss_sum_ / (double)readings_;
	}
	s.ping_worst = ping_worst_;
	s.loss_worst = loss_worst_;
	s.audio_typical_ms = (int)(audio_queue_.percentile(0.5) + 0.5);
	s.audio_low_ms = std::max(audio_low_ms_, 0);
	s.audio_high_ms = audio_high_ms_;
	s.draw = draw_.spread();
	s.mbit_avg = s.seconds > 0 ? (double)bytes_ * 8.0 / 1e6 / s.seconds : 0;
	for(size_t i = 0; i < rows_.size(); i++)
	{
		const Row &row = rows_[i];
		// The last second may be a short one, and the busiest second is not judged by it
		if(i + 1 < rows_.size() || rows_.size() == 1)
			s.mbit_peak = std::max(s.mbit_peak, (double)row.bytes * 8.0 / 1e6);
		if(row.gap_max < kPauseMs)
			continue;
		// The gap is noted in the second the next picture came in. If the sound ran dry
		// around then, nothing was arriving at all; if not, only the picture was missing.
		s.pauses++;
		size_t from = i - std::min<size_t>(i, (size_t)(row.gap_max / 1000.0f) + 1);
		size_t to = std::min(i + 1, rows_.size() - 1);
		bool dry = false;
		for(size_t k = from; k <= to; k++)
			dry = dry || rows_[k].audio_dry > 0 || rows_[k].sound_gap_max > kPauseMs / 2;
		// Sound is small and gets through where pictures don't. Their numbers tell. A stream set
		// to 60 a second may only carry 30 or fewer.
		if(!dry && (double)row.missing >= 0.25 * row.gap_max / 1000.0 * std::max(setup_.fps, 1))
		{
			s.pauses_lost++;
			s.longest_lost_ms = std::max(s.longest_lost_ms, (double)row.gap_max);
		}
		else if(!dry)
		{
			s.pauses_with_sound++;
			s.longest_pause_ms = std::max(s.longest_pause_ms, (double)row.gap_max);
		}
		else
			s.longest_standstill_ms = std::max(s.longest_standstill_ms, (double)row.gap_max);
	}
	// Several pictures lost in one second: a dropout, as the app counts them too
	for(size_t i = 0; i < rows_.size(); i++)
	{
		if(rows_[i].lost < kDropoutPictures)
			continue;
		s.dropouts++;
		if(s.dropouts <= 4)
			s.dropout_times += fmt("%s%d:%02d", s.dropouts > 1 ? ", " : "", (int)(i / 60), (int)(i % 60));
	}
	if(s.dropouts > 4)
		s.dropout_times += fmt(" and %llu more", (unsigned long long)(s.dropouts - 4));
	// How many pictures the console sent in a second: over whole seconds only, and not
	// those around a pause, in which it wasn't sending for reasons of its own
	{
		uint64_t sent = 0, counted = 0;
		for(size_t i = 1; i + 1 < rows_.size(); i++)
		{
			const Row &row = rows_[i];
			const Row &next = rows_[i + 1];
			if(row.arrived == 0 || row.gap_max >= kPauseMs || next.gap_max >= kPauseMs || (next.arrived == 0 && i + 2 < rows_.size()))
				continue;
			sent += row.arrived + (numbered_ ? row.missing : row.lost);
			counted++;
		}
		if(counted >= 30)
			s.sent_per_second = (double)sent / (double)counted;
	}
	s.audio_speed_low = audio_speed_low_;
	s.audio_speed_high = audio_speed_high_;
	s.audio_dry = last_reading_.audio_dry_total;
	s.audio_dropped = last_reading_.audio_dropped_total;

	if(s.seconds < kMinSeconds || s.arrived < kMinPictures)
	{
		s.findings.push_back("The stream was too short to say much about it.");
		return s;
	}

	const double frame_ms = 1000.0 / (double)std::max(setup_.fps, 1);
	const double refresh_ms = device_.refresh_hz > 1 ? 1000.0 / device_.refresh_hz : 1000.0 / 60.0;
	const double minutes = s.seconds / 60.0;

	if(shown_)
		s.findings.push_back(fmt("From arriving to being handed to the display, a picture typically spent %.1f ms in the app "
			"(19 out of 20: less than %.1f ms).", s.in_app.typical, s.in_app.p95));

	// Switched on and then not doing anything is worth knowing, though it does no harm
	if(!device_.direct_video.empty() && device_.direct_video != "in use")
		s.findings.push_back(fmt("Direct video is switched on but was %s. Pictures took the usual way through memory.",
			device_.direct_video.c_str()));

	// Whether the network has been named as a cause already, for the wording further down
	bool network_named = false;
	double lost_share = (double)s.lost / (double)(s.arrived + s.lost);
	if(lost_share > 0.003)
	{
		s.trouble = true;
		network_named = true;
		s.findings.push_back(fmt("The network lost data: %llu pictures (%.1f %%) never arrived whole. A cable, or 5 GHz Wi-Fi close "
			"to the router, helps most; a lower bitrate or resolution in Settings > Video does too.",
			(unsigned long long)s.lost, lost_share * 100.0));
	}
	else if(s.loss_avg > 0.005)
		s.findings.push_back(fmt("%.1f %% of the data was lost on the way, but nearly all of it could be repaired: hardly any picture suffered.",
			s.loss_avg * 100.0));
	const uint64_t standstills = s.pauses - s.pauses_with_sound - s.pauses_lost;
	if(standstills)
	{
		s.trouble = true;
		network_named = true;
		s.findings.push_back(fmt("%s nothing arrived for more than a second, neither picture nor sound (the longest: %.1f s). "
			"The connection stood still: that is the network.", Times(standstills).c_str(),
			s.longest_standstill_ms / 1000.0));
	}
	if(s.pauses_lost)
	{
		s.trouble = true;
		network_named = true;
		s.findings.push_back(fmt("%s so much was lost that no picture came through for more than a second, while the sound went on (the longest: %.1f s). "
			"That is the network.", Times(s.pauses_lost).c_str(), s.longest_lost_ms / 1000.0));
	}
	if(s.pauses_with_sound)
		s.findings.push_back(fmt("%s the console sent no picture for more than a second while the sound went on (the longest: %.1f s). "
			"Nothing was lost, so this was the console itself, as when a game starts or its screen changes over, and not the network.",
			Times(s.pauses_with_sound).c_str(), s.longest_pause_ms / 1000.0));
	const double fps = (double)std::max(setup_.fps, 1);
	if(s.sent_per_second > 0 && s.sent_per_second < 0.99 * fps)
	{
		if(s.sent_per_second < 0.95 * fps)
			s.trouble = true;
		s.findings.push_back(fmt("The console sent fewer pictures than the %d a second it was asked for: %.1f on average, with none of the missing ones lost on the way. "
			"That is decided on the console's side: its picture is busy and it leaves some out, or the game itself runs slower.",
			setup_.fps, s.sent_per_second));
	}
	if(s.gap.p99 > 2.5 * frame_ms)
	{
		s.trouble = true;
		network_named = true;
		s.findings.push_back(fmt("Pictures arrived unevenly: one in a hundred came more than %.0f ms after the one before it "
			"(%.1f ms would be even). That is the network; on Wi-Fi usually a weak signal or other devices using it.",
			s.gap.p99, frame_ms));
	}
	const bool direct_in_use = device_.direct_video == "in use";
	if(s.decode.p95 > 0.7 * frame_ms && direct_in_use && s.decode.typical < 0.3 * frame_ms)
		// With direct video the decoder shares the graphics device with drawing
		s.findings.push_back(fmt("Decoding itself was quick, %.1f ms typically. One picture in twenty took more than %.1f ms: "
			"the decoder had to wait while another picture was being handed to the display.", s.decode.typical, s.decode.p95));
	else if(s.decode.p95 > 0.7 * frame_ms)
	{
		s.trouble = true;
		bool software = device_.decoder.find("software") != std::string::npos;
		s.findings.push_back(fmt("Decoding takes long on this device: more than %.1f ms for one picture in twenty, with a new one "
			"due every %.1f ms. %s", s.decode.p95, frame_ms,
			software ? "The pictures are decoded by the processor, not the graphics chip; a lower resolution in Settings > Video makes it easier."
				: "A lower resolution in Settings > Video makes it easier."));
	}
	if(s.decode_errors > 3)
	{
		s.trouble = true;
		s.findings.push_back(fmt("%llu pictures could not be decoded.", (unsigned long long)s.decode_errors));
	}
	if(s.draw.p99 > frame_ms)
	{
		s.trouble = true;
		s.findings.push_back(fmt("Drawing took long: more than %.0f ms for one picture in a hundred, with a new one due every %.1f ms. "
			"Something is keeping this device or its graphics card busy.", s.draw.p99, frame_ms));
	}
	else if(s.draw.worst > 6 * frame_ms)
		s.findings.push_back(fmt("Now and then drawing a picture took long, %.0f ms at the worst. The second by second part shows when (draw_max).",
			s.draw.worst));
	const bool reserve = !device_.smoothness.empty() && device_.smoothness != "quickest";
	if(reserve && s.app_wait.p95 > 0.5 * frame_ms && s.app_wait.p95 < 5 * frame_ms)
		s.findings.push_back(fmt("Pictures were kept back for %.0f ms typically, so that the movement stays even although they arrive unevenly. "
			"Settings > Video > Smoothness decides how much of that there is.", s.app_wait.typical));
	else if(s.app_wait.p95 > 0.5 * frame_ms && device_.vsync && s.display_wait.p95 > 0.5 * refresh_ms)
		// The app wasn't busy, it was waiting itself
		s.findings.push_back(fmt("Decoded pictures had to wait their turn, more than %.1f ms for one in twenty, while the picture before "
			"them was being handed to the display. That comes with vertical sync.", s.app_wait.p95));
	else if(s.app_wait.p95 > 0.5 * frame_ms)
	{
		s.trouble = true;
		s.findings.push_back(fmt("Decoded pictures had to wait for the app: more than %.1f ms for one in twenty. Something is "
			"keeping this device busy.", s.app_wait.p95));
	}
	uint64_t not_shown = s.replaced + s.skipped;
	if((double)not_shown > 0.01 * (double)s.arrived)
	{
		// Pictures that come late come several at once, and the display takes them one by one
		const bool bunched = s.gap.p95 > 1.6 * frame_ms;
		s.trouble = s.trouble || !bunched;
		std::string text = fmt("%llu pictures (%.1f %%) were ready but never shown, because a newer one was there first. ",
			(unsigned long long)not_shown, 100.0 * (double)not_shown / (double)s.arrived);
		text += bunched ? std::string("They arrived several at once after a hold-up on the way; showing only the newest keeps the delay short.")
			: fmt("This device or its display is not keeping up with %d pictures a second.", setup_.fps);
		s.findings.push_back(text);
	}
	else if(s.skipped)
		s.findings.push_back(fmt("%s a picture was left out on purpose, to keep the delay short.", Times(s.skipped).c_str()));
	if(device_.vsync && s.display_wait.typical > 0.3 * refresh_ms)
		s.findings.push_back(fmt("Pictures usually waited %.0f ms for the display to take them.", s.display_wait.typical));
	if(s.dropouts)
	{
		// Now and then is how Wi-Fi is; more than once a minute is trouble
		if((double)s.dropouts > std::max(3.0, minutes))
		{
			s.trouble = true;
			network_named = true;
		}
		s.findings.push_back(fmt("%s several pictures were lost at once (at %s): short dropouts of the network, which is when "
			"\"Unstable connection\" is shown.%s",
			Times(s.dropouts).c_str(), s.dropout_times.c_str(),
			weak_link_.empty() ? " A cable instead of Wi-Fi, for the console above all, is what helps against them." : ""));
	}
	if(!weak_link_.empty() && (network_named || s.dropouts))
		s.findings.push_back(weak_link_);
	// Hold-ups are far too short for the weak link finder, but they show in how quickly the
	// router answers. Asked four times a second, it meets a few hold-ups of 40 ms with about
	// one question in three seconds, if they are on this side of it.
	else if(s.gap.p99 > 2.5 * frame_ms && s.held_up_seconds >= 20)
	{
		const double both = (double)s.held_up_with_router / (double)s.held_up_seconds;
		if(both >= 0.25)
			s.findings.push_back(fmt("In %.0f %% of the seconds with a hold-up the router here was slow to answer as well. So they mostly "
				"happen between this device and its router%s", both * 100.0,
				wifi_ ? ", on its Wi-Fi. A cable, the 5 GHz band or being closer to the router should help." : ". That connection is worth a look first."));
		else if(both <= 0.12)
			s.findings.push_back(fmt("In %.0f %% of the seconds with a hold-up the router here still answered quickly. So most of them are not on this "
				"device's own connection, but %s", (1.0 - both) * 100.0,
				setup_.home_network ? "between the router and the console. A network cable for the console is what helps against that."
					: "further away: the internet connection here or at home, or the console's own. If the console is on Wi-Fi, a cable for it is the first thing to try."));
	}
	// More than now and then: more than once a minute
	if((double)s.audio_dry > std::max(3.0, minutes))
	{
		s.trouble = true;
		s.findings.push_back(fmt("The sound ran dry %s: its data came too late. That is the network%s.",
			times(s.audio_dry).c_str(), network_named ? " as well" : ""));
	}
	else if(s.audio_dry)
		s.findings.push_back(fmt("The sound ran dry %s after a short hold-up in the network, and caught up by itself.",
			times(s.audio_dry).c_str()));
	if(s.audio_dropped > 3)
	{
		s.trouble = true;
		s.findings.push_back(fmt("%s sound had become too old after a hold-up in the network and was dropped.",
			Times(s.audio_dropped).c_str()));
	}
	// Whether anything was said beyond the time a picture spent in the app
	bool remarks = s.findings.size() > (shown_ ? 1u : 0u);
	if(!s.trouble)
		s.findings.push_back(remarks ? "Nothing else stood out: the stream ran cleanly." : "Nothing stood out: the stream ran cleanly.");
	return s;
}

std::string StreamReport::text(size_t max_rows) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_)
		return std::string();
	Summary s = summary_locked();
	std::string out = "Farplay stream report\n";
	out += fmt("Farplay %s on %s, %s\n", setup_.app_version.c_str(), setup_.system.c_str(), setup_.when.c_str());
	out += fmt("Stream: %dx%d at %d pictures a second, %s, up to %d kbit/s, %s\n", setup_.width, setup_.height, setup_.fps,
		setup_.codec.c_str(), setup_.bitrate_kbps, setup_.home_network ? "home network" : "over the internet");
	out += fmt("Decoder: %s\n", device_.decoder.empty() ? "unknown" : device_.decoder.c_str());
	if(!device_.direct_video.empty())
		out += fmt("Direct video: %s\n", device_.direct_video.c_str());
	out += fmt("Display: %s, %.0f Hz, vertical sync %s\n", device_.renderer.empty() ? "unknown" : device_.renderer.c_str(),
		device_.refresh_hz, device_.vsync ? "on" : "off");
	if(!device_.smoothness.empty())
		out += fmt("Smoothness: %s\n", device_.smoothness.c_str());
	out += "Length: " + length_text(s.seconds) + "\n";

	out += "\nWhat it says\n";
	for(const std::string &finding : s.findings)
		out += "- " + finding + "\n";

	out += "\nTimes in milliseconds: typical / 95 % are below / 99 % are below / worst\n";
	out += spread_line("between pictures", s.gap);
	out += spread_line("between those shown", s.shown_gap);
	out += spread_line("decoding", s.decode);
	out += spread_line("waiting for the app", s.app_wait);
	out += spread_line("drawing", s.draw);
	out += spread_line("waiting for display", s.display_wait);
	out += spread_line("in the app in total", s.in_app);
	if(s.sent_per_second > 0)
		out += fmt("Sent by the console: %.1f pictures a second\n", s.sent_per_second);
	out += fmt("Pictures: %llu arrived, %llu shown, %llu lost on the way, %llu replaced by a newer one, %llu left out, %llu not decodable\n",
		(unsigned long long)s.arrived, (unsigned long long)s.shown, (unsigned long long)s.lost, (unsigned long long)s.replaced,
		(unsigned long long)s.skipped, (unsigned long long)s.decode_errors);
	if(s.missing >= 0)
		out += fmt("Never reached the decoder, by the console's own numbering: %lld (lost, or useless until a fresh picture came after a loss)\n",
			(long long)s.missing);
	// The ping is measured once, while connecting
	out += s.ping_avg <= 0 ? fmt("Network: ping not known, loss %.2f %% on average (worst %.1f %%)\n", s.loss_avg * 100.0, s.loss_worst * 100.0)
		: fmt("Network: ping %.0f ms when connecting, loss %.2f %% on average (worst %.1f %%)\n",
		s.ping_avg, s.loss_avg * 100.0, s.loss_worst * 100.0);
	if(s.router_asked)
		out += fmt("The router here: answered in %.1f ms typically, 95 %% within %.1f, 99 %% within %.1f, at worst %.1f (%s)\n",
			s.router.typical, s.router.p95, s.router.p99, s.router.worst, wifi_ ? "Wi-Fi" : "not known to be Wi-Fi");
	out += fmt("Video data: %.1f Mbit/s on average, %.1f in the busiest second\n", s.mbit_avg, s.mbit_peak);
	out += fmt("Sound: %d ms queued typically (between %d and %d), ran dry %s, old sound dropped %s, speed %.3f to %.3f\n",
		s.audio_typical_ms, s.audio_low_ms, s.audio_high_ms, times(s.audio_dry).c_str(), times(s.audio_dropped).c_str(),
		s.audio_speed_low, s.audio_speed_high);

	size_t first = 0;
	if(max_rows && rows_.size() > max_rows)
		first = rows_.size() - max_rows;
	out += "\nSecond by second";
	if(first)
		out += fmt(" (the last %d of %d)", (int)(rows_.size() - first), (int)rows_.size());
	out += "\n   time arrived shown lost unshown  mbit gap_max dec_avg dec_max appwait_max draw_max dispwait_max inapp_avg inapp_max  ping loss% sound_ms speed router_max\n";
	size_t note = 0;
	for(size_t i = 0; i < rows_.size(); i++)
	{
		std::string notes;
		for(; note < notes_.size() && notes_[note].first <= i; note++)
			if(notes_[note].first == i)
				notes += (notes.empty() ? "  # " : "; ") + notes_[note].second;
		if(i < first)
			continue;
		const Row &r = rows_[i];
		float shown = (float)std::max<uint32_t>(r.shown, 1);
		out += fmt("%4d:%02d %7u %5u %4u %7u %5.1f %7.1f %7.1f %7.1f %11.1f %8.1f %12.1f %9.1f %9.1f", (int)(i / 60), (int)(i % 60),
			r.arrived, r.shown, r.lost, r.replaced + r.skipped, (double)r.bytes * 8.0 / 1e6, r.gap_max, r.decode_sum / shown, r.decode_max,
			r.app_wait_max, r.draw_max, r.display_wait_max, r.in_app_sum / shown, r.in_app_max);
		if(r.has_reading)
		{
			out += fmt(" %5.0f %5.1f %8d %5.3f", r.ping, r.loss * 100.0f, r.audio_ms, r.audio_speed);
			if(r.router_max >= 0)
				out += fmt(" %10.1f", r.router_max);
			if(r.audio_dry)
				notes += fmt("%ssound ran dry", notes.empty() ? "  # " : "; ");
			if(r.audio_dropped)
				notes += fmt("%sold sound dropped", notes.empty() ? "  # " : "; ");
		}
		out += notes + "\n";
	}
	return out;
}

} // namespace fp
