// What the game is drawing: each draw's stage of the world (stages.cpp).
#pragma once

#include <windows.h>

#include <cstdint>

namespace ujapi {

// A stage's number, as the game has it (RenderEdge's names).
enum Stage : uint32_t {
    STAGE_SKY = 0,
    STAGE_GROUND = 1,
    STAGE_FOG_OF_WAR = 2,
    STAGE_GROUND_SHADOWS = 3,
    STAGE_WATER_SHADOWS = 4,
    STAGE_WEATHER = 6,
    STAGE_SELECTION_CIRCLES = 7,
    STAGE_INDICATORS = 8,
    STAGE_FOOTPRINTS = 9,
    STAGE_DOODADS = 10,
    STAGE_UNITS = 11,
    STAGE_DESTRUCTIBLES = 13,
    STAGE_WATER = 14,
    STAGE_SELECTION_BOXES = 15,
    STAGE_OCCLUSION_MASK = 17,
    STAGE_BUILDINGS = 18,
    STAGE_UBERSPLATS = 19,
    STAGE_LIGHTNING = 20,
    STAGE_FLOATING_TEXT = 21,
    // Not in a stage: the interface, the cinematic filter, the menus.
    STAGE_NONE = 255,
};

// The stage being drawn.
uint32_t stage();

// Hooks Game.dll's stages; false: not 1.26a's (the stage then NONE).
bool stages(HMODULE game);

} // namespace ujapi
