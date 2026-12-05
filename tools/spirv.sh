#!/usr/bin/env bash
# Vulkan's shaders: the HLSL of src/d3d11/hlsl.cpp (tools/spirv.cpp) compiled
# to SPIR-V by glslang (glslangValidator) into src/vk/spirv.h, which is
# committed: building ujapi needs neither. Run it after changing hlsl.cpp.
set -euo pipefail
cd "$(dirname "$0")/.."
out=build/spirv
mkdir -p "$out"
c++ -std=c++17 -O1 -o "$out/spirv" tools/spirv.cpp src/d3d11/hlsl.cpp
"$out/spirv" "$out"
spv() { # file stage entry name
    glslangValidator -D -V --target-env vulkan1.1 -Os -S "$2" -e "$3" --vn "$4" -o "$out/$4.h" "$out/$1" >/dev/null ||
        { glslangValidator -D -V --target-env vulkan1.1 -S "$2" -e "$3" "$out/$1"; exit 1; }
}
spv ffp.hlsl vert vs FFP_VS
spv ffp.hlsl frag ps FFP_PS
spv ffp.hlsl frag ps_water FFP_WATER
spv ffp.hlsl vert vs_shadow FFP_SHADOW_VS
spv ffp.hlsl frag ps_shadow FFP_SHADOW_PS
spv ffp_flat.hlsl vert vs FLAT_VS
spv ffp_flat.hlsl frag ps FLAT_PS
spv ffp_flat.hlsl frag ps_water FLAT_WATER
spv ao.hlsl vert vs AO_VS
spv ao.hlsl frag fs_ao AO_PS
spv ao.hlsl frag fs_blur BLUR_PS
{
    echo "// Made by tools/spirv.sh from src/d3d11/hlsl.cpp: don't edit."
    echo "#pragma once"
    echo "#include <cstdint>"
    for h in "$out"/[A-Z]*.h; do sed -e '/^\/\//d' -e 's/^const uint32_t/static const uint32_t/' "$h"; done
} > src/vk/spirv.h
ls -l src/vk/spirv.h
