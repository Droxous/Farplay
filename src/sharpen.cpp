// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "sharpen.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace fp {

namespace {

// strength 100 adds the full difference to the neighbours' average, in 1/256ths
inline int gain_for(int strength)
{
	return std::clamp(strength, 0, 100) * 256 / 100;
}

template<typename T>
void sharpen_rows(const T *src, int src_stride, T *dst, int dst_stride, int width, int height, int strength, int max_value)
{
	if(width <= 0 || height <= 0)
		return;
	auto src_row = [&](int y) { return (const T *)((const uint8_t *)src + (std::ptrdiff_t)y * src_stride); };
	auto dst_row = [&](int y) { return (T *)((uint8_t *)dst + (std::ptrdiff_t)y * dst_stride); };
	const int gain = gain_for(strength);
	// A sample moves by at most an eighth of the range
	const int limit = std::max(1, (max_value + 1) / 8);
	if(gain == 0 || width < 3 || height < 3)
	{
		for(int y = 0; y < height; y++)
			std::memcpy(dst_row(y), src_row(y), (size_t)width * sizeof(T));
		return;
	}
	// The outermost samples have no full set of neighbours and stay as they are
	std::memcpy(dst_row(0), src_row(0), (size_t)width * sizeof(T));
	std::memcpy(dst_row(height - 1), src_row(height - 1), (size_t)width * sizeof(T));
	for(int y = 1; y < height - 1; y++)
	{
		const T *above = src_row(y - 1);
		const T *row = src_row(y);
		const T *below = src_row(y + 1);
		T *out = dst_row(y);
		out[0] = row[0];
		out[width - 1] = row[width - 1];
		for(int x = 1; x < width - 1; x++)
		{
			int centre = row[x];
			// Four times the difference between the sample and its neighbours' average
			int detail = centre * 4 - above[x] - below[x] - row[x - 1] - row[x + 1];
			int change = (detail * gain) / 1024;
			change = std::min(limit, std::max(-limit, change));
			out[x] = (T)std::min(max_value, std::max(0, centre + change));
		}
	}
}

} // namespace

void sharpen_plane8(const uint8_t *src, int src_stride, uint8_t *dst, int dst_stride, int width, int height, int strength)
{
	sharpen_rows<uint8_t>(src, src_stride, dst, dst_stride, width, height, strength, 255);
}

void sharpen_plane16(const uint16_t *src, int src_stride, uint16_t *dst, int dst_stride, int width, int height, int strength, int max_value)
{
	sharpen_rows<uint16_t>(src, src_stride, dst, dst_stride, width, height, strength, max_value);
}

} // namespace fp
