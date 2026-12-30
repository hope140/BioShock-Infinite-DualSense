#pragma once

#include "common/game_state.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>

namespace bsi_ds {

// Smooth perceptual sub-linear curve for footsteps so slow/normal walking has clear
// heel-strike presence while sprint stays weighty without causing hand numbness.
struct FootstepProfile {
    float strength;
};

inline FootstepProfile FootstepAtSpeed(float speedUu) {
    const float v = std::clamp((speedUu - 60.0f) / 540.0f, 0.0f, 1.0f);
    const float strength = (speedUu <= 1.0f) ? 0.0f : std::clamp(0.28f + 0.72f * std::pow(v, 0.72f), 0.25f, 1.0f);
    return {strength};
}

inline SurfaceMaterial ClassifySurfaceMaterial(const char* rawName) {
    if (!rawName || !rawName[0]) return SurfaceMaterial::Default;
    char lower[128]{};
    size_t n = 0;
    for (; rawName[n] && n + 1 < sizeof(lower); ++n) {
        lower[n] = static_cast<char>(std::tolower(static_cast<unsigned char>(rawName[n])));
    }
    lower[n] = '\0';
    const std::string_view sv(lower, n);
    auto has = [&](std::string_view needle) { return sv.find(needle) != std::string_view::npos; };

    if (has("water") || has("puddle") || has("wet") || has("shallow") || has("splash") || has("liquid"))
        return SurfaceMaterial::Water;
    if (has("carpet") || has("rug") || has("fabric") || has("cloth") || has("velvet") || has("upholster"))
        return SurfaceMaterial::Carpet;
    if (has("ceramic") || has("porcelain")) return SurfaceMaterial::Ceramic;
    if (has("brick")) return SurfaceMaterial::Brick;
    if (has("hollow")) {
        if (has("metal") || has("steel")) return SurfaceMaterial::HollowMetal;
        if (has("wood") || has("plank")) return SurfaceMaterial::HollowWood;
    }
    if (has("metal") || has("steel") || has("iron") || has("tin") || has("grate") || has("brass") ||
        has("copper") || has("pipe") || has("hull") || has("catwalk"))
        return SurfaceMaterial::Metal;
    if (has("wood") || has("plank") || has("deck") || has("timber") || has("board") || has("parquet") || has("dock"))
        return SurfaceMaterial::Wood;
    if (has("grass") || has("foliage") || has("leaf") || has("leaves") || has("moss") || has("turf"))
        return SurfaceMaterial::Grass;
    if (has("gravel") || has("sand") || has("pebble") || has("rubble") || has("cinder") || has("snow"))
        return SurfaceMaterial::Gravel;
    if (has("dirt") || has("mud") || has("earth") || has("soil") || has("clay"))
        return SurfaceMaterial::Dirt;
    if (has("stair") || has("step"))
        return SurfaceMaterial::Stairs;
    if (has("stone") || has("concrete") || has("marble") || has("brick") || has("tile") || has("cobble") ||
        has("rock") || has("cement") || has("granite") || has("pavement") || has("glass") || has("plaster"))
        return SurfaceMaterial::Stone;
    return SurfaceMaterial::Default;
}

inline const char* SurfaceMaterialName(SurfaceMaterial m) {
    switch (m) {
        case SurfaceMaterial::Ceramic: return "Ceramic";
        case SurfaceMaterial::HollowWood: return "HollowWood";
        case SurfaceMaterial::HollowMetal: return "HollowMetal";
        case SurfaceMaterial::Brick: return "Brick";
        case SurfaceMaterial::Stone:  return "Stone";
        case SurfaceMaterial::Wood:   return "Wood";
        case SurfaceMaterial::Metal:  return "Metal";
        case SurfaceMaterial::Carpet: return "Carpet";
        case SurfaceMaterial::Dirt:   return "Dirt";
        case SurfaceMaterial::Grass:  return "Grass";
        case SurfaceMaterial::Gravel: return "Gravel";
        case SurfaceMaterial::Water:  return "Water";
        case SurfaceMaterial::Stairs: return "Stairs";
        case SurfaceMaterial::Default:
        default:                      return "Default";
    }
}

} // namespace bsi_ds
