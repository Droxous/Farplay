// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "night_sound.h"

#include <algorithm>
#include <cmath>

namespace fp {

namespace {

constexpr double kMiddleDb = -23.0; // sounds this loud stay as they are
constexpr double kEvenOut = 0.6;    // how much of the distance to that is taken away
constexpr double kMostUp = 12.0;
constexpr double kMostDown = -14.0;
constexpr double kQuietDb = -52.0;  // below this it is background noise, which isn't brought up...
constexpr double kSilentDb = -66.0; // ...at all from here on
constexpr double kCeiling = 0.97;   // of full scale

constexpr double kPowerMs = 12.0;
constexpr double kDownMs = 8.0;     // an explosion is caught quickly
constexpr double kUpMs = 450.0;     // and let go of slowly, or the sound would pump
constexpr double kFadeMs = 250.0;

} // namespace

double NightSound::settled_gain_db(double level_db)
{
	double gain = std::clamp((kMiddleDb - level_db) * kEvenOut, kMostDown, kMostUp);
	if(gain > 0 && level_db < kQuietDb)
		gain *= std::clamp((level_db - kSilentDb) / (kQuietDb - kSilentDb), 0.0, 1.0);
	return gain;
}

void NightSound::reset()
{
	mix_ = on_ ? 1 : 0;
	power_ = 0;
	gain_db_ = 0;
	last_gain_ = 1;
}

void NightSound::process(int16_t *samples, size_t frames, int channels, int rate)
{
	if(!samples || !frames || channels <= 0 || rate <= 0 || !busy())
		return;
	const size_t wide = (size_t)channels;
	const size_t blocks = (frames + kBlock - 1) / kBlock;
	gains_.resize(blocks);
	for(size_t b = 0; b < blocks; b++)
	{
		const size_t first = b * kBlock, count = std::min(kBlock, frames - first);
		const double ms = (double)count * 1000.0 / rate;
		double sum = 0;
		int peak = 0;
		for(size_t i = first * wide; i < (first + count) * wide; i++)
		{
			const int s = samples[i];
			sum += (double)s * s;
			peak = std::max(peak, std::abs(s));
		}
		const double power = sum / ((double)(count * wide) * 32768.0 * 32768.0);
		power_ += (power - power_) * (1.0 - std::exp(-ms / kPowerMs));
		const double target = settled_gain_db(10.0 * std::log10(power_ + 1e-12));
		gain_db_ += (target - gain_db_) * (1.0 - std::exp(-ms / (target < gain_db_ ? kDownMs : kUpMs)));
		mix_ = std::clamp(mix_ + (on_ ? ms : -ms) / kFadeMs, 0.0, 1.0);
		double gain = std::pow(10.0, gain_db_ * mix_ / 20.0);
		// The first moment of a bang comes before the loudness has followed
		if(gain > 1.0 && peak * gain > kCeiling * 32768.0)
			gain = std::max(1.0, kCeiling * 32768.0 / peak);
		gains_[b] = gain;
	}
	// The rest of this packet is known already, so the gain can be down when a bang starts
	for(size_t b = blocks - 1; b > 0; b--)
		gains_[b - 1] = std::min(gains_[b - 1], gains_[b] * 1.15);
	double from = last_gain_;
	for(size_t b = 0; b < blocks; b++)
	{
		const size_t first = b * kBlock, count = std::min(kBlock, frames - first);
		// No higher at either end of a block than the block can take
		const double to = b + 1 < blocks ? std::min(gains_[b], gains_[b + 1]) : gains_[b];
		for(size_t i = 0; i < count; i++)
		{
			const double gain = from + (to - from) * (double)(i + 1) / (double)count;
			for(size_t c = 0; c < wide; c++)
			{
				int16_t &s = samples[(first + i) * wide + c];
				s = (int16_t)std::lrint(std::clamp(s * gain, -32768.0, 32767.0));
			}
		}
		from = to;
	}
	last_gain_ = from;
	if(!on_ && mix_ <= 0)
		reset();
}

} // namespace fp
