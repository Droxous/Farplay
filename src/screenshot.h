// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>

struct AVFrame;

namespace fp {

// Writes a decoded video picture as a PNG file, at the picture's own resolution
bool save_frame_png(const AVFrame *frame, const std::string &path, std::string &error);

// Where the next screenshot goes: the user's pictures folder where there is one,
// otherwise the app's own folder. Creates the folder. Empty if that fails.
std::string next_screenshot_path();
// The same for recordings and saved replays: the user's videos folder
std::string next_video_path();
std::string video_folder(bool create);

} // namespace fp
