// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "recorder.h"
#include "log.h"
#include "main_queue.h"
#include "mkv_writer.h"
#include "video_decoder.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace fp {

namespace {

// While nothing else makes the console send one: how often a full picture is asked for,
// so that what is kept in memory always has a place a file can start at, and a recording
// has places to jump to
constexpr int64_t kKeyframeIntervalMs = 10000;
// While a recording waits for its first full picture
constexpr uint64_t kKeyframeRetryMs = 1000;
constexpr uint64_t kKeyframeRequestGapMs = 2500;
// Never keep more than this in memory, whatever the bitrate
constexpr size_t kReplayMaxBytes = 400u * 1024 * 1024;

// Arrival times jitter with the network. Pictures and sound are evenly spaced at the
// console, so follow the even spacing and only lean towards the arrival time.
// learn: a step that is only roughly known is corrected along the way, so that nothing of a
// constant difference remains.
double smooth_time(double previous, double step, double arrival, double *learn = nullptr)
{
	if(previous < 0)
		return arrival;
	double expected = previous + step;
	const double off = arrival - expected;
	if(std::fabs(off) > 150.0)
		return std::max(arrival, previous + 1.0); // a gap in the stream: start again from the clock
	if(!learn)
		return std::max(previous + 1.0, expected + off * 0.05);
	*learn += off * 0.0025;
	return std::max(previous + 1.0, expected + off * 0.1);
}

} // namespace

double opus_packet_ms(const uint8_t *data, size_t size)
{
	if(!data || size == 0)
		return 0;
	static const double silk[] = {10, 20, 40, 60};
	static const double hybrid[] = {10, 20};
	static const double celt[] = {2.5, 5, 10, 20};
	int config = data[0] >> 3;
	double frame = config < 12 ? silk[config & 3] : config < 16 ? hybrid[config & 1] : celt[config & 3];
	int frames = 1;
	switch(data[0] & 3)
	{
		case 0: frames = 1; break;
		case 1:
		case 2: frames = 2; break;
		default:
			if(size < 2)
				return 0;
			frames = data[1] & 0x3f;
			break;
	}
	return frame * frames;
}

StreamRecorder::StreamRecorder()
{
	start_ns_ = SDL_GetTicksNS();
}

StreamRecorder::~StreamRecorder()
{
	stop_recording();
	if(record_thread_.joinable())
		record_thread_.join();
	if(replay_thread_.joinable())
		replay_thread_.join();
}

int64_t StreamRecorder::clock_ms() const
{
	if(clock_)
		return clock_();
	return (int64_t)((SDL_GetTicksNS() - start_ns_) / 1000000ull);
}

void StreamRecorder::configure(const Config &config)
{
	std::lock_guard<std::mutex> lock(mutex_);
	config_ = config;
	if(config_.fps <= 0)
		config_.fps = 60;
}

void StreamRecorder::set_replay_seconds(int seconds)
{
	replay_seconds_ = std::clamp(seconds, 0, 120);
	if(seconds <= 0)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		replay_.clear();
		replay_bytes_ = 0;
	}
}

std::vector<uint8_t> StreamRecorder::parameter_sets_locked() const
{
	std::vector<uint8_t> out;
	static const uint8_t start_code[] = {0, 0, 0, 1};
	for(const auto &[type, unit] : sets_)
	{
		out.insert(out.end(), start_code, start_code + 4);
		out.insert(out.end(), unit.begin(), unit.end());
	}
	return out;
}

void StreamRecorder::trim_replay_locked()
{
	if(replay_.empty())
		return;
	int64_t window_ms = (int64_t)replay_seconds_ * 1000;
	int64_t newest = replay_.back()->time_ms;
	// Everything before the last full picture that is at least the wanted time old can go
	size_t cut = 0;
	for(size_t i = 0; i < replay_.size(); i++)
	{
		const Packet &p = *replay_[i];
		if(newest - p.time_ms < window_ms)
			break;
		if(p.video && p.key)
			cut = i;
	}
	// Without full pictures nothing here can ever be saved; don't let it grow without end
	if(cut == 0)
	{
		while(!replay_.empty() && (newest - replay_.front()->time_ms > window_ms * 2 + 30000 || replay_bytes_ > kReplayMaxBytes))
		{
			replay_bytes_ -= replay_.front()->data.size();
			replay_.pop_front();
		}
		return;
	}
	for(size_t i = 0; i < cut; i++)
	{
		replay_bytes_ -= replay_.front()->data.size();
		replay_.pop_front();
	}
	while(!replay_.empty() && replay_bytes_ > kReplayMaxBytes)
	{
		replay_bytes_ -= replay_.front()->data.size();
		replay_.pop_front();
	}
}

void StreamRecorder::on_video(const uint8_t *data, size_t size, int frames_lost)
{
	if(!data || size == 0)
		return;
	int64_t arrival = clock_ms();
	std::lock_guard<std::mutex> lock(mutex_);
	bool hevc = config_.hevc;
	bool key = false;
	bool picture = false;
	bool has_sets = false;
	for(const auto &[nal, len] : split_annexb(data, size))
	{
		int type = hevc ? (nal[0] >> 1) & 0x3f : nal[0] & 0x1f;
		if(hevc ? (type >= 32 && type <= 34) : (type == 7 || type == 8))
		{
			sets_[type].assign(nal, nal + len);
			has_sets = true;
		}
		else if(hevc ? type < 32 : (type >= 1 && type <= 5))
			picture = true;
		if(hevc ? (type >= 16 && type <= 23) : type == 5)
			key = true;
	}
	// Some full pictures don't carry the label
	if(picture && !key)
		key = VideoDecoder::is_keyframe(data, size, hevc);
	if(!picture)
		return; // the parameter sets by themselves
	const double asked = 1000.0 / config_.fps;
	if(video_step_ <= 0)
		video_step_ = asked;
	const int pictures = 1 + std::max(0, frames_lost);
	const double previous = video_time_;
	video_time_ = smooth_time(video_time_, video_step_ * pictures, (double)arrival, &video_step_);
	video_arrivals_.emplace_back((int64_t)arrival, pictures);
	if(video_arrivals_.size() > 6)
		video_arrivals_.pop_front();
	const double off = (double)arrival - video_time_;
	video_off_ = off > 30 ? std::max(video_off_, 0) + 1 : off < -30 ? std::min(video_off_, 0) - 1 : 0;
	if(std::abs(video_off_) >= 4 && video_arrivals_.size() == 6)
	{
		int count = 0;
		for(size_t i = 1; i < video_arrivals_.size(); i++)
			count += video_arrivals_[i].second;
		video_step_ = (double)(video_arrivals_.back().first - video_arrivals_.front().first) / count;
		// A small jump now rather than being off for longer, but never back
		video_time_ = std::max(previous + 1, video_time_ + off / 2);
		video_off_ = 0;
	}
	video_step_ = std::clamp(video_step_, asked * 0.9, asked * 5.0);
	if(key)
		last_key_ms_ = arrival;

	bool keep = replay_seconds_ > 0;
	bool record = recording_ && (record_started_ || key);
	if(!keep && !record)
		return;
	auto packet = std::make_shared<Packet>();
	packet->video = true;
	packet->key = key;
	packet->time_ms = (int64_t)video_time_;
	// The console may change the size of its picture during a stream. It sends the new
	// parameter sets ahead, by themselves. Every full picture carries the ones it was made
	// with, so that a file with such a change in it can be decoded from any of them.
	if(key && !has_sets)
		packet->data = parameter_sets_locked();
	packet->data.insert(packet->data.end(), data, data + size);
	if(keep)
	{
		replay_.push_back(packet);
		replay_bytes_ += packet->data.size();
		trim_replay_locked();
	}
	if(record)
	{
		if(!record_started_)
		{
			record_started_ = true;
			record_origin_ms_ = packet->time_ms;
		}
		recorded_ms_ = (uint64_t)std::max<int64_t>(0, packet->time_ms - record_origin_ms_);
		record_queue_.push_back(packet);
		record_cv_.notify_one();
	}
}

void StreamRecorder::on_audio(const uint8_t *data, size_t size)
{
	if(!data || size == 0)
		return;
	int64_t arrival = clock_ms();
	std::lock_guard<std::mutex> lock(mutex_);
	if(!config_.audio)
		return;
	double length = opus_packet_ms(data, size);
	if(length <= 0)
		return;
	audio_time_ = smooth_time(audio_time_, length, (double)arrival);
	bool keep = replay_seconds_ > 0;
	bool record = recording_ && record_started_;
	if(!keep && !record)
		return;
	auto packet = std::make_shared<Packet>();
	packet->time_ms = (int64_t)audio_time_;
	packet->data.assign(data, data + size);
	if(keep)
	{
		replay_.push_back(packet);
		replay_bytes_ += packet->data.size();
	}
	if(record && packet->time_ms >= record_origin_ms_)
	{
		record_queue_.push_back(packet);
		record_cv_.notify_one();
	}
}

bool StreamRecorder::wants_keyframe(uint64_t now_ms)
{
	std::lock_guard<std::mutex> lock(mutex_);
	bool waiting = recording_ && !record_started_;
	bool due = false;
	if(waiting)
		due = now_ms - last_request_ms_ >= kKeyframeRetryMs;
	else if(replay_seconds_ > 0 || recording_)
	{
		int64_t since_key = last_key_ms_ < 0 ? kKeyframeIntervalMs : clock_ms() - last_key_ms_;
		due = since_key >= kKeyframeIntervalMs && now_ms - last_request_ms_ >= kKeyframeRequestGapMs;
	}
	if(due)
		last_request_ms_ = now_ms;
	return due;
}

void StreamRecorder::finish(const std::string &path, bool ok, bool partial, bool replay, double seconds)
{
	Finished f;
	f.path = path;
	f.ok = ok;
	f.partial = !ok && partial;
	f.replay = replay;
	f.seconds = seconds;
	{
		std::lock_guard<std::mutex> lock(finished_mutex_);
		finished_.push_back(f);
	}
	wake_main();
}

bool StreamRecorder::poll_finished(Finished &out)
{
	std::lock_guard<std::mutex> lock(finished_mutex_);
	if(finished_.empty())
		return false;
	out = finished_.front();
	finished_.pop_front();
	return true;
}

bool StreamRecorder::start_recording(const std::string &path, std::string &error)
{
	if(recording_)
	{
		error = "a recording is already running";
		return false;
	}
	// The thread of a recording that was stopped has finished its file by now or will shortly
	if(record_thread_.joinable())
		record_thread_.join();
	MkvWriter::Video video;
	MkvWriter::Audio audio;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		video.hevc = config_.hevc;
		video.width = config_.width;
		video.height = config_.height;
		video.parameter_sets = parameter_sets_locked();
		audio.present = config_.audio;
	}
	auto writer = std::make_unique<MkvWriter>();
	if(!writer->open(path, video, audio, error))
		return false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		record_writer_ = std::move(writer);
		record_path_ = path;
		record_queue_.clear();
		record_started_ = false;
		record_stop_ = false;
		recorded_ms_ = 0;
		last_request_ms_ = 0;
		recording_ = true;
	}
	record_thread_ = std::thread([this] { record_thread_main(); });
	return true;
}

void StreamRecorder::stop_recording()
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if(!recording_)
			return;
		recording_ = false;
		record_stop_ = true;
	}
	record_cv_.notify_all();
}

void StreamRecorder::record_thread_main()
{
	bool ok = true;
	int64_t origin = 0;
	bool wrote_anything = false;
	for(;;)
	{
		std::deque<PacketPtr> batch;
		bool stop;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			record_cv_.wait(lock, [this] { return record_stop_ || !record_queue_.empty(); });
			batch.swap(record_queue_);
			stop = record_stop_;
			origin = record_origin_ms_;
		}
		for(const PacketPtr &p : batch)
		{
			int64_t time = p->time_ms - origin;
			if(p->video)
				ok = record_writer_->write_video(p->data.data(), p->data.size(), time, p->key) && ok;
			else
				ok = record_writer_->write_audio(p->data.data(), p->data.size(), time) && ok;
			wrote_anything = true;
		}
		if(stop)
			break;
		if(!ok)
		{
			// The disk is full or gone: no point in collecting more
			std::lock_guard<std::mutex> lock(mutex_);
			recording_ = false;
			record_queue_.clear();
			break;
		}
	}
	ok = record_writer_->close() && ok;
	std::string path;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		path = record_path_;
		record_writer_.reset();
		record_queue_.clear();
	}
	if(!wrote_anything)
	{
		// Stopped before a single picture: an empty file is of no use to anyone
		SDL_RemovePath(path.c_str());
		ok = false;
	}
	double seconds = (double)recorded_ms_.load() / 1000.0;
	finish(path, ok, wrote_anything && seconds >= 1, false, seconds);
}

void StreamRecorder::finish_all()
{
	stop_recording();
	if(record_thread_.joinable())
		record_thread_.join();
	if(replay_thread_.joinable())
		replay_thread_.join();
}

double StreamRecorder::replay_available_seconds()
{
	std::lock_guard<std::mutex> lock(mutex_);
	for(const PacketPtr &p : replay_)
		if(p->video && p->key)
			return (double)(replay_.back()->time_ms - p->time_ms) / 1000.0;
	return 0;
}

bool StreamRecorder::save_replay(const std::string &path, std::string &error)
{
	if(replay_seconds_ <= 0)
	{
		error = "instant replay is turned off";
		return false;
	}
	if(replay_busy_)
	{
		error = "the last one is still being saved";
		return false;
	}
	if(replay_thread_.joinable())
		replay_thread_.join();
	std::vector<PacketPtr> packets;
	MkvWriter::Video video;
	MkvWriter::Audio audio;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		// From the newest full picture that still leaves the wanted length, or the oldest one there is
		int64_t window_ms = (int64_t)replay_seconds_ * 1000;
		int64_t newest = replay_.empty() ? 0 : replay_.back()->time_ms;
		size_t first = SIZE_MAX;
		for(size_t i = 0; i < replay_.size(); i++)
		{
			const Packet &p = *replay_[i];
			if(!p.video || !p.key)
				continue;
			if(first == SIZE_MAX || newest - p.time_ms >= window_ms)
				first = i;
			else
				break;
		}
		if(first == SIZE_MAX)
		{
			error = "there is nothing to save yet";
			return false;
		}
		packets.assign(replay_.begin() + (ptrdiff_t)first, replay_.end());
		video.hevc = config_.hevc;
		video.width = config_.width;
		video.height = config_.height;
		video.parameter_sets = parameter_sets_locked();
		audio.present = config_.audio;
	}
	auto writer = std::make_shared<MkvWriter>();
	if(!writer->open(path, video, audio, error))
		return false;
	replay_busy_ = true;
	replay_thread_ = std::thread([this, writer, packets = std::move(packets), path] {
		bool ok = true;
		int64_t origin = packets.front()->time_ms;
		for(const PacketPtr &p : packets)
		{
			int64_t time = p->time_ms - origin;
			if(time < 0)
				continue; // sound from just before the first picture
			if(p->video)
				ok = writer->write_video(p->data.data(), p->data.size(), time, p->key) && ok;
			else
				ok = writer->write_audio(p->data.data(), p->data.size(), time) && ok;
		}
		ok = writer->close() && ok;
		double seconds = (double)(packets.back()->time_ms - origin) / 1000.0;
		replay_busy_ = false;
		finish(path, ok, seconds >= 1, true, seconds);
	});
	return true;
}

} // namespace fp
