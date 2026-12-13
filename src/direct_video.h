// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>
#include <SDL3/SDL.h>

struct AVBufferRef;
struct AVFrame;

namespace fp {

// "Direct video": on Windows the graphics card decodes the pictures, and with this they
// also stay on it until they are shown, instead of being copied into memory and sent
// back for drawing. For that the decoder has to work with the very device the renderer
// draws with (Direct3D 11).
//
// Everything here does nothing on other systems, and on Windows with another renderer.

// A decoding device for FFmpeg that is the renderer's own, or nullptr when that isn't
// possible; why then says in a few words what stood in the way. The caller owns the
// reference (av_buffer_unref).
AVBufferRef *direct_video_device(SDL_Renderer *renderer, std::string *why = nullptr);

// Whether the frame is a picture on the graphics card of the kind handled here
bool direct_video_frame(const AVFrame *frame);

// The texture format that takes such a picture as it is, or SDL_PIXELFORMAT_UNKNOWN
SDL_PixelFormat direct_video_format(const AVFrame *frame);

// Copies the picture into the texture, on the graphics card. The texture must have been
// made by this renderer with static access, in direct_video_format(), and with the
// picture's width and height. False if anything doesn't fit; nothing is drawn then.
bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame);

} // namespace fp
