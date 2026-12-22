// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "noise_reducer.h"

#include <rnnoise.h>

#include <algorithm>
#include <cmath>

namespace fp {

NoiseReducer::~NoiseReducer()
{
	reset();
}

void NoiseReducer::reset()
{
	if(state_)
		rnnoise_destroy(state_);
	state_ = nullptr;
}

void NoiseReducer::process(int16_t *samples, size_t frames, int channels)
{
	if(frames != kFrames || channels < 1)
		return;
	if(!state_)
		state_ = rnnoise_create(nullptr);
	if(!state_)
		return;
	float voice[kFrames];
	for(size_t i = 0; i < kFrames; i++)
	{
		int sum = 0;
		for(int c = 0; c < channels; c++)
			sum += samples[i * (size_t)channels + (size_t)c];
		voice[i] = (float)sum / (float)channels;
	}
	rnnoise_process_frame(state_, voice, voice);
	for(size_t i = 0; i < kFrames; i++)
	{
		const int16_t value = (int16_t)std::lrint(std::clamp(voice[i], -32768.0f, 32767.0f));
		for(int c = 0; c < channels; c++)
			samples[i * (size_t)channels + (size_t)c] = value;
	}
}

} // namespace fp
