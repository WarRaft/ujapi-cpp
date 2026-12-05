// Settings: ujapi.ini next to ujapi.dll, section [graphics]. A setting
// missing or not understood is its default.
#pragma once

namespace ujapi {

enum class Renderer {
    // The game's own Direct3D 8.
    NATIVE,
    // Direct3D 8 on Direct3D 11 (src/d3d11); the game's own where there's
    // no Direct3D 11 of feature level 10.0 or later.
    D3D11,
    // Vulkan: not made yet (the game's own).
    VULKAN,
};

struct Config {
    // renderer=native|d3d11|vulkan (d3d11).
    Renderer renderer = Renderer::D3D11;
    // shadows=1|0 (1): the sun's shadows of our own (d3d11), the game's
    // otherwise.
    bool shadows = true;
    // shadow_strength= how much of the sun a shadow takes, 0 to 1 (0.5).
    float shadow_strength = 0.5f;
    // reflections=1|0 (1): reflections on the game's water (d3d11).
    bool reflections = true;
};

const Config &config();

} // namespace ujapi
