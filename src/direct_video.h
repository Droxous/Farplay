// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>
#include <SDL3/SDL.h>

struct AVBufferRef;
struct AVFrame;

namespace fp {

// "Direct video": the graphics chip decodes the pictures, and with this they also stay on
// it until they are shown, instead of being copied into memory and sent back for drawing.
// How that works depends on the system:
//   Windows        the decoder works with the renderer's own Direct3D 11 device, and the
//                  picture is copied from one texture into another there
//   iPhone, Mac    the renderer (Metal) draws the decoder's own picture
//   Linux          the decoder's picture (VA-API) becomes the content of the renderer's
//                  textures (OpenGL, with a window made through EGL)
//   Android        the decoder draws into a queue of pictures, and the newest of them
//                  becomes the content of the renderer's texture (OpenGL ES)
// Anywhere else, or with another renderer, everything here says no and nothing changes.

// A decoding device for FFmpeg whose pictures this renderer can show directly, or nullptr
// when that isn't possible; why then says in a few words what stood in the way. hdr: the
// stream has 10 bit pictures. The caller owns the reference (av_buffer_unref).
AVBufferRef *direct_video_device(SDL_Renderer *renderer, bool hdr, std::string *why = nullptr);

// To be called before the window system is started, with whether direct video is wanted:
// on Linux the window has to be made in a certain way for it
void direct_video_prepare_window(bool wanted);

// Whether the frame is a picture on the graphics chip of the kind handled here
bool direct_video_frame(const AVFrame *frame);

// Called by the decoder with each picture that is going to stay on the graphics chip, as
// soon as it is there
void direct_video_decoded(AVFrame *frame, AVBufferRef *device);

// Whether pictures from this device can also be copied into memory (av_hwframe_transfer_data).
// If not, the decoder has to be opened anew to get them there.
bool direct_video_readable(const AVBufferRef *device);

// The texture that takes such a picture
struct DirectTarget
{
	SDL_PixelFormat format = SDL_PIXELFORMAT_UNKNOWN;
	// Its size. Decoders work in blocks, so it can be a little larger than the picture,
	// which is then in the upper left corner.
	int width = 0;
	int height = 0;
	// If set, the texture has to be made for this one picture, with this as
	// SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER
	void *pixelbuffer = nullptr;
	// Set when the decoder hasn't delivered the picture yet. The target is then the one
	// before it, or there is none.
	bool late = false;
};
bool direct_video_target(const AVFrame *frame, DirectTarget &target);

// Puts the picture into the texture, without it leaving the graphics chip. The texture must
// have been made by this renderer, as direct_video_target() says and with static access.
// False if anything doesn't fit; the texture must not be drawn then. The frame has to be
// kept for as long as the texture shows it.
bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame);

} // namespace fp
