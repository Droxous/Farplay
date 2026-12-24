// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "audio.h"
#include "log.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fp {

namespace {

constexpr int kAudioEmptyMs = 2;
constexpr int kHapticsRate = 3000;
constexpr int kHapticsMaxQueuedMs = 60;

std::vector<std::string> device_names(bool recording)
{
	std::vector<std::string> out;
	int count = 0;
	SDL_AudioDeviceID *ids = recording ? SDL_GetAudioRecordingDevices(&count) : SDL_GetAudioPlaybackDevices(&count);
	for(int i = 0; ids && i < count; i++)
	{
		const char *name = SDL_GetAudioDeviceName(ids[i]);
		if(name && *name)
			out.push_back(name);
	}
	SDL_free(ids);
	return out;
}

SDL_AudioDeviceID find_device(const std::string &name, bool recording)
{
	SDL_AudioDeviceID fallback = recording ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
	if(name.empty())
		return fallback;
	int count = 0;
	SDL_AudioDeviceID *ids = recording ? SDL_GetAudioRecordingDevices(&count) : SDL_GetAudioPlaybackDevices(&count);
	SDL_AudioDeviceID found = 0;
	for(int i = 0; ids && i < count; i++)
	{
		const char *n = SDL_GetAudioDeviceName(ids[i]);
		if(n && name == n)
		{
			found = ids[i];
			break;
		}
	}
	SDL_free(ids);
	if(!found)
	{
		LOGW("Audio device \"%s\" is not connected, using the system default", name.c_str());
		return fallback;
	}
	return found;
}

bool is_default_device(SDL_AudioDeviceID id)
{
	return id == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK || id == SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
}

} // namespace

std::vector<std::string> audio_playback_device_names()
{
	return device_names(false);
}

std::vector<std::string> audio_recording_device_names()
{
	return device_names(true);
}

bool default_output_is_controller()
{
	const char *name = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
	return name && !contains_ci(name, "Xbox") && (contains_ci(name, "DualSense") || contains_ci(name, "Wireless Controller"));
}

// --- AudioOutput -----------------------------------------------------------

AudioOutput::~AudioOutput()
{
	close();
}

bool AudioOutput::open(const std::string &device_name, int channels, int rate)
{
	close();
	SDL_AudioSpec spec;
	spec.format = SDL_AUDIO_S16;
	spec.channels = channels;
	spec.freq = rate;
	SDL_AudioDeviceID device = find_device(device_name, false);
	device_name_ = device_name;
	channels_ = channels;
	rate_ = rate;
	on_chosen_ = !is_default_device(device);
	SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(device, &spec, nullptr, nullptr);
	if(!stream && on_chosen_)
	{
		on_chosen_ = false;
		stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	}
	if(!stream)
	{
		LOGE("Could not open an audio output: %s", SDL_GetError());
		return false;
	}
	SDL_SetAudioStreamGain(stream, gain_);
	SDL_ResumeAudioStreamDevice(stream);
	std::lock_guard<std::mutex> lock(mutex_);
	stream_ = stream;
	earlier_underruns_ += pacer_.underruns();
	earlier_clears_ += pacer_.clears();
	pacer_.reset();
	ratio_ = 1.0f;
	last_push_ns_ = 0;
	LOGI("Audio output opened: %d channels at %d Hz", channels, rate);
	return true;
}

void AudioOutput::close()
{
	SDL_AudioStream *stream;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stream = stream_;
		stream_ = nullptr;
	}
	if(stream)
		SDL_DestroyAudioStream(stream);
}

void AudioOutput::set_device(const std::string &device_name)
{
	if(channels_ > 0 && device_name != device_name_)
		open(device_name, channels_, rate_);
}

void AudioOutput::devices_changed()
{
	if(channels_ <= 0)
		return;
	if(!is_open())
	{
		// There was nothing to play on before
		open(std::string(device_name_), channels_, rate_);
		return;
	}
	// The system's default is followed by SDL
	if(device_name_.empty())
		return;
	bool there = !is_default_device(find_device(device_name_, false));
	if(there != on_chosen_)
		open(std::string(device_name_), channels_, rate_);
}

void AudioOutput::push(const int16_t *samples, size_t frames, bool made_up)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!stream_ || !frames || rate_ <= 0 || channels_ <= 0)
		return;
	int bytes_per_ms = rate_ * channels_ * (int)sizeof(int16_t) / 1000;
	if(bytes_per_ms <= 0)
		return;
	int queued_ms = SDL_GetAudioStreamQueued(stream_) / bytes_per_ms;
	// A last sliver the device hasn't collected yet is as good as nothing
	if(queued_ms < kAudioEmptyMs)
		queued_ms = 0;
	const int block_ms = (int)(frames * 1000 / (size_t)rate_);
	const uint64_t now_ns = SDL_GetTicksNS();
	const int late_ms = last_push_ns_ ? (int)std::min<uint64_t>((now_ns - last_push_ns_) / 1000000, 10000) - block_ms : 0;
	last_push_ns_ = now_ns;
	// The time of a lost block has passed in silence already. Playing something in its place
	// now would only make the sound late.
	if(made_up && queued_ms == 0)
		return;
	AudioPacer::Step step = pacer_.push(queued_ms, block_ms, late_ms);
	if(step.clear)
	{
		// Catch up after a long network stall instead of staying late
		SDL_ClearAudioStream(stream_);
	}
	if(step.silence_ms > 0)
	{
		silence_.assign((size_t)step.silence_ms * (size_t)rate_ / 1000 * (size_t)channels_, 0);
		SDL_PutAudioStreamData(stream_, silence_.data(), (int)(silence_.size() * sizeof(int16_t)));
	}
	if(step.ratio != ratio_ && SDL_SetAudioStreamFrequencyRatio(stream_, step.ratio))
		ratio_ = step.ratio;
	if(night_.busy())
	{
		evened_.assign(samples, samples + frames * (size_t)channels_);
		night_.process(evened_.data(), frames, channels_, rate_);
		samples = evened_.data();
	}
	SDL_PutAudioStreamData(stream_, samples, (int)(frames * (size_t)channels_ * sizeof(int16_t)));
}

void AudioOutput::set_night(bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	night_.set_on(on);
}

void AudioOutput::set_volume(float gain)
{
	std::lock_guard<std::mutex> lock(mutex_);
	gain_ = gain < 0 ? 0 : gain;
	if(stream_)
		SDL_SetAudioStreamGain(stream_, gain_);
}

int AudioOutput::queued_ms()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!stream_)
		return 0;
	int bytes_per_ms = rate_ * channels_ * (int)sizeof(int16_t) / 1000;
	return bytes_per_ms > 0 ? SDL_GetAudioStreamQueued(stream_) / bytes_per_ms : 0;
}

uint64_t AudioOutput::clears()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return earlier_clears_ + pacer_.clears();
}

double AudioOutput::speed()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ratio_;
}

uint64_t AudioOutput::underruns()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return earlier_underruns_ + pacer_.underruns();
}

// --- MicInput --------------------------------------------------------------

MicInput::~MicInput()
{
	close();
}

bool MicInput::open(const std::string &device_name, int channels, int rate, size_t frames_per_block, FrameCallback cb)
{
	close();
	cb_ = std::move(cb);
	block_.assign(frames_per_block * channels, 0);
	block_bytes_ = block_.size() * sizeof(int16_t);
	SDL_AudioSpec spec;
	spec.format = SDL_AUDIO_S16;
	spec.channels = channels;
	spec.freq = rate;
	SDL_AudioDeviceID device = find_device(device_name, true);
	device_name_ = device_name;
	on_chosen_ = !is_default_device(device);
	stream_ = SDL_OpenAudioDeviceStream(device, &spec, stream_cb, this);
	if(!stream_ && on_chosen_)
	{
		on_chosen_ = false;
		stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, stream_cb, this);
	}
	if(!stream_)
	{
		LOGE("Could not open a microphone: %s", SDL_GetError());
		return false;
	}
	LOGI("Microphone opened: %d channels at %d Hz", channels, rate);
	return true;
}

bool MicInput::usable(const std::string &device_name) const
{
	if(!stream_ || device_name != device_name_)
		return false;
	return device_name.empty() || on_chosen_ == !is_default_device(find_device(device_name, true));
}

bool MicInput::any()
{
	int count = 0;
	SDL_free(SDL_GetAudioRecordingDevices(&count));
	return count > 0;
}

void MicInput::close()
{
	if(stream_)
		SDL_DestroyAudioStream(stream_);
	stream_ = nullptr;
}

void MicInput::set_paused(bool paused)
{
	if(!stream_)
		return;
	if(paused)
	{
		SDL_PauseAudioStreamDevice(stream_);
		SDL_ClearAudioStream(stream_);
	}
	else
		SDL_ResumeAudioStreamDevice(stream_);
}

void SDLCALL MicInput::stream_cb(void *userdata, SDL_AudioStream *stream, int additional, int total)
{
	MicInput *self = (MicInput *)userdata;
	while(SDL_GetAudioStreamAvailable(stream) >= (int)self->block_bytes_)
	{
		int got = SDL_GetAudioStreamData(stream, self->block_.data(), (int)self->block_bytes_);
		if(got != (int)self->block_bytes_)
			break;
		if(self->cb_)
			self->cb_(self->block_.data(), self->block_.size());
	}
}

// --- HapticsOutput ---------------------------------------------------------

HapticsOutput::~HapticsOutput()
{
	close();
}

bool HapticsOutput::open()
{
	close();
	int count = 0;
	SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&count);
	// "DualSense Wireless Controller" on Linux and macOS, "Wireless Controller" on Windows.
	// That is also what a DualShock 4 calls itself, so all of them are tried.
	std::vector<std::pair<SDL_AudioDeviceID, std::string>> candidates;
	for(int i = 0; ids && i < count; i++)
	{
		const char *name = SDL_GetAudioDeviceName(ids[i]);
		if(!name)
			continue;
		if(contains_ci(name, "DualSense"))
			candidates.insert(candidates.begin(), {ids[i], name});
		else if(contains_ci(name, "Wireless Controller"))
			candidates.push_back({ids[i], name});
	}
	SDL_free(ids);
	for(const auto &candidate : candidates)
		if(open_device(candidate.first, candidate.second))
			return true;
	return false;
}

bool HapticsOutput::open_device(SDL_AudioDeviceID found, const std::string &found_name)
{
	SDL_AudioSpec spec;
	spec.format = SDL_AUDIO_S16;
	spec.channels = 4;
	spec.freq = kHapticsRate;
	SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(found, &spec, nullptr, nullptr);
	if(!stream)
	{
		LOGW("Could not open \"%s\" for haptics: %s", found_name.c_str(), SDL_GetError());
		return false;
	}
	SDL_AudioSpec device_spec;
	if(SDL_GetAudioStreamFormat(stream, nullptr, &device_spec) && device_spec.channels < 4)
	{
		// Without the rear channels the haptics would come out of the controller's speaker
		LOGW("\"%s\" is set up with %d channels; haptics need it configured as a 4 channel (quadraphonic) device",
			found_name.c_str(), device_spec.channels);
		SDL_DestroyAudioStream(stream);
		return false;
	}
	SDL_ResumeAudioStreamDevice(stream);
	std::lock_guard<std::mutex> lock(mutex_);
	stream_ = stream;
	open_ = true;
	LOGI("Haptics output opened on \"%s\"", found_name.c_str());
	return true;
}

void HapticsOutput::close()
{
	SDL_AudioStream *stream;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stream = stream_;
		stream_ = nullptr;
		open_ = false;
	}
	if(stream)
		SDL_DestroyAudioStream(stream);
}

void HapticsOutput::push(const uint8_t *buf, size_t size, float gain)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!stream_ || size < 4)
		return;
	size_t frames = size / 4;
	scratch_.resize(frames * 4);
	for(size_t i = 0; i < frames; i++)
	{
		int16_t l, r;
		memcpy(&l, buf + i * 4, 2);
		memcpy(&r, buf + i * 4 + 2, 2);
		float fl = (float)l * gain;
		float fr = (float)r * gain;
		// Front channels are the speaker and stay silent, rear channels drive the actuators
		scratch_[i * 4] = 0;
		scratch_[i * 4 + 1] = 0;
		scratch_[i * 4 + 2] = (int16_t)SDL_clamp(fl, -32768.0f, 32767.0f);
		scratch_[i * 4 + 3] = (int16_t)SDL_clamp(fr, -32768.0f, 32767.0f);
	}
	int bytes_per_ms = kHapticsRate * 4 * (int)sizeof(int16_t) / 1000;
	if(SDL_GetAudioStreamQueued(stream_) > kHapticsMaxQueuedMs * bytes_per_ms)
		SDL_ClearAudioStream(stream_);
	SDL_PutAudioStreamData(stream_, scratch_.data(), (int)(scratch_.size() * sizeof(int16_t)));
}

void haptics_amplitude(const uint8_t *buf, size_t size, float &left, float &right)
{
	left = right = 0;
	size_t frames = size / 4;
	if(!frames)
		return;
	uint64_t sum_l = 0, sum_r = 0;
	for(size_t i = 0; i < frames; i++)
	{
		int16_t l, r;
		memcpy(&l, buf + i * 4, 2);
		memcpy(&r, buf + i * 4 + 2, 2);
		sum_l += (uint64_t)(l < 0 ? -(int)l : (int)l);
		sum_r += (uint64_t)(r < 0 ? -(int)r : (int)r);
	}
	left = (float)sum_l / (float)frames / 32768.0f;
	right = (float)sum_r / (float)frames / 32768.0f;
}

} // namespace fp
