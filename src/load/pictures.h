// The textures' JPEG pictures decoded on threads: what the renderer
// (src/d3d11/resources.cpp) and pictures.cpp say to each other.
#pragma once

#include <d3d8.h>

#include <cstdint>
#include <memory>

namespace ujapi {
namespace load {

struct Picture;

// A texture's level is being locked, its pixels at `to`: the picture that
// will be there, or none.
std::shared_ptr<Picture> picture_for(uint8_t *to, UINT w, UINT h, D3DFORMAT format);

// Its pixels are there: waited for, or decoded here and now if no thread has
// begun it.
void wait(Picture &p);

// The renderer is ours (pictures.cpp needs it): Direct3D 8's device made by
// src/d3d11.
void renderer_is_ours();

} // namespace load
} // namespace ujapi
