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
	gap_ = decode_ = app_wait_ = display_wait_ = in_app_ = audio_queue_ = Histogram();
	arrived_ = shown_ = 0;
	last_reading_ = Reading();
	has_reading_ = false;
	ping_sum_ = ping_worst_ = loss_sum_ = loss_worst_ = mbit_sum_ = 0;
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

void StreamReport::arrived(uint64_t now_ns, size_t bytes)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	Row &row = row_at(now_ns);
	row.arrived++;
	row.bytes += (uint32_t)std::min<size_t>(bytes, 0x7fffffff);
	arrived_++;
	if(last_arrival_ns_ && now_ns >= last_arrival_ns_)
	{
		double gap = (double)(now_ns - last_arrival_ns_) / 1e6;
		gap_.add(gap);
		row.gap_max = std::max(row.gap_max, (float)gap);
	}
	last_arrival_ns_ = now_ns;
}

void StreamReport::shown(const Picture &p)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!started_ || end_ns_)
		return;
	double app_wait = p.taken_ns > p.decoded_ns ? (double)(p.taken_ns - p.decoded_ns) / 1e6 : 0;
	double in_app = p.shown_ns > p.arrival_ns ? (double)(p.shown_ns - p.arrival_ns) / 1e6 : 0;
	decode_.add(p.decode_ms);
	app_wait_.add(app_wait);
	display_wait_.add(p.display_wait_ms);
	in_app_.add(in_app);
	shown_++;
	Row &row = row_at(p.shown_ns);
	row.shown++;
	row.decode_sum += (float)p.decode_ms;
	row.decode_max = std::max(row.decode_max, (float)p.decode_ms);
	row.app_wait_max = std::max(row.app_wait_max, (float)app_wait);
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
	row.mbit = (float)r.mbit;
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
	mbit_sum_ += r.mbit;
	audio_queue_.add(r.audio_queue_ms);
	audio_low_ms_ = audio_low_ms_ < 0 ? r.audio_queue_ms : std::min(audio_low_ms_, r.audio_queue_ms);
	audio_high_ms_ = std::max(audio_high_ms_, r.audio_queue_ms);
	audio_speed_low_ = std::min(audio_speed_low_, r.audio_speed);
	audio_speed_high_ = std::max(audio_speed_high_, r.audio_speed);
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
	s.replaced = last_reading_.replaced_total;
	s.skipped = last_reading_.skipped_total;
	s.decode_errors = last_reading_.decode_errors_total;
	s.gap = gap_.spread();
	s.decode = decode_.spread();
	s.app_wait = app_wait_.spread();
	s.display_wait = display_wait_.spread();
	s.in_app = in_app_.spread();
	if(readings_)
	{
		s.ping_avg = ping_sum_ / (double)readings_;
		s.loss_avg = loss_sum_ / (double)readings_;
		s.mbit_avg = mbit_sum_ / (double)readings_;
	}
	s.ping_worst = ping_worst_;
	s.loss_worst = loss_worst_;
	s.audio_typical_ms = (int)(audio_queue_.percentile(0.5) + 0.5);
	s.audio_low_ms = std::max(audio_low_ms_, 0);
	s.audio_high_ms = audio_high_ms_;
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

	double lost_share = (double)s.lost / (double)(s.arrived + s.lost);
	if(lost_share > 0.003 || s.loss_avg > 0.005)
	{
		s.trouble = true;
		s.findings.push_back(fmt("The network lost data: %llu pictures (%.1f %%) never arrived whole. A cable, or 5 GHz Wi-Fi close "
			"to the router, helps most; a lower bitrate or resolution in Settings > Video does too.",
			(unsigned long long)s.lost, lost_share * 100.0));
	}
	if(s.gap.p99 > 2.5 * frame_ms)
	{
		s.trouble = true;
		s.findings.push_back(fmt("Pictures arrived unevenly: one in a hundred came more than %.0f ms after the one before it "
			"(%.1f ms would be even). That is the network; on Wi-Fi usually a weak signal or other devices using it.",
			s.gap.p99, frame_ms));
	}
	if(s.decode.p95 > 0.7 * frame_ms)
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
	if(s.app_wait.p95 > 0.5 * frame_ms)
	{
		s.trouble = true;
		s.findings.push_back(fmt("Decoded pictures had to wait for the app: more than %.1f ms for one in twenty. Something is "
			"keeping this device busy.", s.app_wait.p95));
	}
	uint64_t not_shown = s.replaced + s.skipped;
	if((double)not_shown > 0.01 * (double)s.arrived)
	{
		s.trouble = true;
		s.findings.push_back(fmt("%llu pictures (%.1f %%) were ready but never shown, because a newer one was there first. "
			"This device or its display is not keeping up with %d pictures a second.",
			(unsigned long long)not_shown, 100.0 * (double)not_shown / (double)s.arrived, setup_.fps));
	}
	else if(s.skipped)
		s.findings.push_back(fmt("%s a picture was left out on purpose, to keep the delay short.", times(s.skipped).c_str()));
	if(device_.vsync && s.display_wait.typical > 0.3 * refresh_ms)
		s.findings.push_back(fmt("Pictures usually waited %.0f ms for the display to take them.", s.display_wait.typical));
	if((double)s.audio_dry > std::max(2.0, minutes / 2.0))
	{
		s.trouble = true;
		s.findings.push_back(fmt("The sound ran dry %s: its data came too late. That is the network as well.",
			times(s.audio_dry).c_str()));
	}
	if(s.audio_dropped > 3)
	{
		s.trouble = true;
		s.findings.push_back(fmt("%s sound had become too old after a hold-up in the network and was dropped.",
			times(s.audio_dropped).c_str()));
	}
	if(!s.trouble)
		s.findings.push_back("Nothing stood out: the stream ran cleanly.");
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
	out += fmt("Stream: %dx%d at %d pictures a second, %s, %d kbit/s, %s\n", setup_.width, setup_.height, setup_.fps,
		setup_.codec.c_str(), setup_.bitrate_kbps, setup_.home_network ? "home network" : "over the internet");
	out += fmt("Decoder: %s\n", device_.decoder.empty() ? "unknown" : device_.decoder.c_str());
	out += fmt("Display: %s, %.0f Hz, vertical sync %s\n", device_.renderer.empty() ? "unknown" : device_.renderer.c_str(),
		device_.refresh_hz, device_.vsync ? "on" : "off");
	out += "Length: " + length_text(s.seconds) + "\n";

	out += "\nWhat it says\n";
	for(const std::string &finding : s.findings)
		out += "- " + finding + "\n";

	out += "\nTimes in milliseconds: typical / 95 % are below / 99 % are below / worst\n";
	out += spread_line("between pictures", s.gap);
	out += spread_line("decoding", s.decode);
	out += spread_line("waiting for the app", s.app_wait);
	out += spread_line("waiting for display", s.display_wait);
	out += spread_line("in the app in total", s.in_app);
	out += fmt("Pictures: %llu arrived, %llu shown, %llu lost on the way, %llu replaced by a newer one, %llu left out, %llu not decodable\n",
		(unsigned long long)s.arrived, (unsigned long long)s.shown, (unsigned long long)s.lost, (unsigned long long)s.replaced,
		(unsigned long long)s.skipped, (unsigned long long)s.decode_errors);
	out += fmt("Network: ping %.0f ms on average (worst %.0f), loss %.2f %% on average (worst %.1f %%), %.1f Mbit/s\n",
		s.ping_avg, s.ping_worst, s.loss_avg * 100.0, s.loss_worst * 100.0, s.mbit_avg);
	out += fmt("Sound: %d ms queued typically (between %d and %d), ran dry %s, old sound dropped %s, speed %.3f to %.3f\n",
		s.audio_typical_ms, s.audio_low_ms, s.audio_high_ms, times(s.audio_dry).c_str(), times(s.audio_dropped).c_str(),
		s.audio_speed_low, s.audio_speed_high);

	size_t first = 0;
	if(max_rows && rows_.size() > max_rows)
		first = rows_.size() - max_rows;
	out += "\nSecond by second";
	if(first)
		out += fmt(" (the last %d of %d)", (int)(rows_.size() - first), (int)rows_.size());
	out += "\n   time arrived shown lost unshown gap_max dec_avg dec_max appwait_max dispwait_max inapp_avg inapp_max  ping loss% mbit sound_ms speed\n";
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
		out += fmt("%4d:%02d %7u %5u %4u %7u %7.1f %7.1f %7.1f %11.1f %12.1f %9.1f %9.1f", (int)(i / 60), (int)(i % 60),
			r.arrived, r.shown, r.lost, r.replaced + r.skipped, r.gap_max, r.decode_sum / shown, r.decode_max,
			r.app_wait_max, r.display_wait_max, r.in_app_sum / shown, r.in_app_max);
		if(r.has_reading)
		{
			out += fmt(" %5.0f %5.1f %4.1f %8d %5.3f", r.ping, r.loss * 100.0f, r.mbit, r.audio_ms, r.audio_speed);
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
