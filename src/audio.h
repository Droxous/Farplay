// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "night_sound.h"
#include "pacing.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace fp {

std::vector<std::string> audio_playback_device_names();
std::vector<std::string> audio_recording_device_names();
// Whether the system plays to a DualSense or DualShock 4 on a cable unless told otherwise
bool default_output_is_controller();

// Game audio playback. push() may be called from any thread.
class AudioOutput
{
	public:
		~AudioOutput();
		// device_name "" = system default. Falls back to the default if the named one is gone.
		bool open(const std::string &device_name, int channels, int rate);
		void close();
		bool is_open() const { return stream_ != nullptr; }
		// Moves to another device while playing. Nothing happens if it is the one in use.
		void set_device(const std::string &device_name);
		// To be called when a playback device came or went. A chosen device that is gone
		// would be played to without a sound, so the default takes over until it is back.
		void devices_changed();
		// made_up: this block stands in for one that was lost
		void push(const int16_t *samples, size_t frames, bool made_up = false);
		void set_volume(float gain);
		// Quiet sounds louder, loud ones softer
		void set_night(bool on);
		// How much sound is waiting to be played
		int queued_ms();
		// Times the sound ran dry, over all devices that were in use
		uint64_t underruns();
		// Times queued sound was thrown away because it had become too old
		uint64_t clears();
		// Playback speed right now: 1 is normal, slightly more or less while the queue is corrected
		double speed();
		int channels() const { return channels_; }
		int rate() const { return rate_; }

	private:
		SDL_AudioStream *stream_ = nullptr;
		// The device asked for, and whether it is the one playing (not the default instead).
		// Only used on the thread that opens and closes.
		std::string device_name_;
		bool on_chosen_ = false;
		float gain_ = 1.0f;
		int channels_ = 0;
		int rate_ = 0;
		// Keeps the queue short without letting it run dry, see pacing.h
		AudioPacer pacer_;
		uint64_t earlier_underruns_ = 0, earlier_clears_ = 0; // with the devices before this one
		float ratio_ = 1.0f;
		uint64_t last_push_ns_ = 0; // when the block before came in, 0 = there was none
		std::vector<int16_t> silence_;
		NightSound night_;
		std::vector<int16_t> evened_;
		std::mutex mutex_;
};

// Microphone capture in fixed size blocks, delivered on SDL's audio thread.
class MicInput
{
	public:
		using FrameCallback = std::function<void(int16_t *samples, size_t frames)>;
		~MicInput();
		bool open(const std::string &device_name, int channels, int rate, size_t frames_per_block, FrameCallback cb);
		void close();
		bool is_open() const { return stream_ != nullptr; }
		// Whether it is open on this device (or on the default because this one is missing)
		bool usable(const std::string &device_name) const;
		// Whether this device has any microphone
		static bool any();
		void set_paused(bool paused);

	private:
		static void SDLCALL stream_cb(void *userdata, SDL_AudioStream *stream, int additional, int total);
		SDL_AudioStream *stream_ = nullptr;
		std::string device_name_;
		bool on_chosen_ = false;
		FrameCallback cb_;
		size_t block_bytes_ = 0;
		std::vector<int16_t> block_;
};

// DualSense haptics: the controller's actuators are the rear channels of the
// 4 channel audio device it exposes over USB.
class HapticsOutput
{
	public:
		~HapticsOutput();
		// Looks for a DualSense audio device and opens it; false if there is none
		bool open();
		void close();
		bool is_open() const { return open_; }
		// buf: interleaved stereo 16 bit samples at 3 kHz, as sent by the console
		void push(const uint8_t *buf, size_t size, float gain);

	private:
		bool open_device(SDL_AudioDeviceID device, const std::string &name);
		SDL_AudioStream *stream_ = nullptr;
		std::atomic<bool> open_{false};
		std::vector<int16_t> scratch_;
		std::mutex mutex_;
};

// Mean absolute amplitude (0..1) of each channel of a stereo 16 bit haptics block
void haptics_amplitude(const uint8_t *buf, size_t size, float &left, float &right);

} // namespace fp
