#pragma once
#include "d3d.h"
#include "ffmpeg.h"

// Decoding video on the graphics card, for everything in the app that shows some.
namespace gl {

// Can this graphics card decode it? Asked first: the processor needs a decoder set up differently.
bool card_decodes(const GpuDevice* gpu, const AVCodecParameters* p);
// Our device, for FFmpeg. It has to outlive every decoder that uses it.
AVBufferRef* share_device(const GpuDevice* gpu);
// For AVCodecContext::get_format.
AVPixelFormat on_the_card(AVCodecContext*, const AVPixelFormat* f);

}  // namespace gl
