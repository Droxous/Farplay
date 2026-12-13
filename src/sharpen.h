// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstdint>

namespace fp {

// Makes the brightness plane of a video picture crisper: every sample is pushed away from
// the average of its four neighbours. strength is 1..100; how far a sample may move is
// limited, so hard edges (text, the game's interface) don't grow bright halos.
// src and dst must not overlap. Strides are in bytes.
void sharpen_plane8(const uint8_t *src, int src_stride, uint8_t *dst, int dst_stride, int width, int height, int strength);
// The same for 16 bit samples whose largest value is max_value (1023 for 10 bit video,
// 65535 for 10 bit video stored in the upper bits)
void sharpen_plane16(const uint16_t *src, int src_stride, uint16_t *dst, int dst_stride, int width, int height, int strength, int max_value);

} // namespace fp
