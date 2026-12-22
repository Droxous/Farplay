// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstdint>

namespace fp {

// Tells a connection that had a bad moment from one that stays bad. Fed once a second with
// whether that second had trouble in it.
class ConnectionWatch
{
	public:
		void second(bool trouble)
		{
			seconds_ = (seconds_ << 1) | (trouble ? 1u : 0u);
			if(known_ < 60)
				known_++;
		}
		void reset() { *this = ConnectionWatch(); }
		// A third of the last half minute had trouble in it, and it isn't over
		bool struggling() const { return count(kWindow) >= kWindow / 3 && count(8) >= 2; }
		// A whole minute without any
		bool steady() const { return known_ >= 60 && count(60) == 0; }

	private:
		static constexpr int kWindow = 30;
		int count(int last) const
		{
			int found = 0;
			for(int i = 0; i < last; i++)
				found += (seconds_ >> i) & 1u;
			return found;
		}
		uint64_t seconds_ = 0; // the latest in the lowest bit
		int known_ = 0;
};

} // namespace fp
