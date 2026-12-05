// The renderers' shaders as HLSL (hlsl.cpp): Direct3D 11 compiles them as
// they're needed, Vulkan's are SPIR-V made of them when ujapi is built.
// Nothing of Windows: tools/spirv.cpp takes them on the machine it builds on.
#pragma once

#include <string>

namespace ujapi {
namespace d11 {

// What a vertex format has: pretransformed (rhw), a normal, colours, texture
// coordinate sets and each one's components.
struct Inputs {
    bool rhw, normal, diffuse, specular;
    unsigned sets;
    unsigned tex_n[8];
};

// The fixed-function pipeline's shader (entry points vs and ps, the water's
// ps_water, and for a transformed format vs_shadow and ps_shadow) of a
// vertex format; nullptr: the generic one (every input, the format in U's
// vf: Vulkan's).
std::string ffp_hlsl(const Inputs *in, bool flat);
// The ambient occlusion's shaders: vs, fs_ao, fs_blur.
extern const char *const AO_HLSL;

} // namespace d11
} // namespace ujapi
