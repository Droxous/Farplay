// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <cstdint>

struct DenoiseState;

namespace fp {

// Takes steady and sudden background noise (fans, keyboards) out of a voice, with RNNoise.
// Works on blocks of 10 ms at 48 kHz and makes the sound 10 ms later than it was.
// Not thread-safe: the microphone's thread has it to itself.
class NoiseReducer
{
	public:
		static constexpr size_t kFrames = 480;
		static constexpr int kRate = 48000;

		NoiseReducer() = default;
		~NoiseReducer();
		NoiseReducer(const NoiseReducer &) = delete;
		NoiseReducer &operator=(const NoiseReducer &) = delete;

		// samples: kFrames times `channels`, interleaved. All channels get the same result,
		// as a microphone is one voice. Anything but kFrames is left as it is.
		void process(int16_t *samples, size_t frames, int channels);
		// Forgets what it has learned of the noise
		void reset();

	private:
		DenoiseState *state_ = nullptr;
};

} // namespace fp
