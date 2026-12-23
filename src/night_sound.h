// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fp {

// Brings loud and quiet closer together, for playing late or with the volume down: voices
// and steps come up, explosions come down. Left and right always change together, so sounds
// stay where they are. Adds no delay.
// Not thread safe: the caller has a lock.
class NightSound
{
	public:
		// Fades over when it changes during a stream
		void set_on(bool on) { on_ = on; }
		// Whether process() would change anything (also while fading out)
		bool busy() const { return on_ || mix_ > 0; }
		// Changes the samples in place
		void process(int16_t *samples, size_t frames, int channels, int rate);
		void reset();

		// What the gain settles at for a steady sound of this loudness, both in decibels
		static double settled_gain_db(double level_db);

	private:
		static constexpr size_t kBlock = 32; // frames that are looked at together
		bool on_ = false;
		double mix_ = 0;    // 0 = as it was sent, 1 = all of it
		double power_ = 0;  // loudness, smoothed over a few milliseconds
		double gain_db_ = 0;
		double last_gain_ = 1; // where the samples before these left off
		std::vector<double> gains_;
};

} // namespace fp
