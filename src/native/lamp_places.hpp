#pragma once
// Every lamp of the game's zones, by its place: its light's full strength by how high it stands over the floor (Mamook's
// torches: near the game's own, over three times that; look's lamps_own), and the lamps no data file places a picture of, a lantern's or a crystal's model alone, which the game
// leaves dark. Made by a tool from the zone files (lamp_places.inl); coordinates as the game has them (+y down).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>
namespace xi12::native {
// A place in tenths of a unit, the strength in tenths (0: never lit: a spare on a shelf, a candle, whose bare wick shows, a lamp in the ruins of Promyvion and Apollyon, or an open, empty lantern in Ruhotz Silvermines), and what stands there: 0 a lamp
// the zone places a picture of (LampFlame), kInHearth such a fire in a fireplace (strength 0 there: its kind's), else
// kLampModels[model - 1], a model alone.
inline constexpr uint8_t kInHearth = 255;
struct LampPlace {
    int32_t x; int16_t y, z; uint8_t strength, model;   // (x: the open sea's ships stand over 3,276.7 units out)
    bool alone() const { return model && model != kInHearth; }
};
#pragma warning(push)
#pragma warning(error : 4305 4309 4838)   // (a number its field cannot hold stops the build: 72 lamps' x once wrapped round)
inline constexpr LampPlace kLampPlaces[]{
#define LAMP_PLACE_ROWS
#include "lamp_places.inl"
#undef LAMP_PLACE_ROWS
};
#pragma warning(pop)
struct LampPlaceZone { int16_t zone; uint16_t first, count; };
inline constexpr LampPlaceZone kLampPlaceZones[]{
#define LAMP_PLACE_ZONES
#include "lamp_places.inl"
#undef LAMP_PLACE_ZONES
};
// A lamp that is a model alone: its name in the zone files, what it is called, how wide it is (nothing in that ball blocks
// its light) and its light's colour where the game has none there.
struct LampModel { char name[17]; const char *kind; float width, colour[3]; };
inline constexpr LampModel kLampModels[]{
#define LAMP_PLACE_MODELS
#include "lamp_places.inl"
#undef LAMP_PLACE_MODELS
};
// (a zone's rows)
struct LampPlaces {
    const LampPlace *first = nullptr; size_t count = 0;
    const LampPlace *begin() const { return first; }
    const LampPlace *end() const { return first + count; }
    size_t size() const { return count; }
    bool empty() const { return !count; }
};
inline LampPlaces lamp_places_in(int zone) {
    for (const LampPlaceZone &z : kLampPlaceZones) if (z.zone == zone) return {kLampPlaces + z.first, z.count};
    return {};
}
// Lanterns the game leaves dark where its own lights are of another colour than ours for them: the Phomiuna Aqueducts (27) and the
// Sacrarium (28), abandoned, their lanterns dark and the zone's lights a cold blue; the Ashu Talif (60), whose lanterns' glass
// is painted a glowing blue. There such a lantern's light is in the
// colour of the zone's lights round it (unlit_tint).
inline bool unlit_tinted(int zone) { return zone == 27 || zone == 28 || zone == 60; }
struct UnlitNear { float at[3], colour[3]; };
// The colour of the lights round a place, its brightest channel 1: their mean, the nearer the more. Untouched where there is none.
inline void unlit_tint(const float at[3], const std::vector<UnlitNear> &lights, float (&tint)[3]) {
    float sum[3]{};
    for (const UnlitNear &l : lights) {
        const float x = l.at[0] - at[0], y = l.at[1] - at[1], z = l.at[2] - at[2];
        const float most = (std::max)(l.colour[0], (std::max)(l.colour[1], l.colour[2]));
        if (!(most > 0)) continue;
        const float near_by = 1.f / (x * x + y * y + z * z + 16.f), share = near_by * near_by / most;
        for (int c = 0; c < 3; ++c) sum[c] += l.colour[c] * share;
    }
    const float most = (std::max)(sum[0], (std::max)(sum[1], sum[2]));
    if (most > 0) for (int c = 0; c < 3; ++c) tint[c] = sum[c] / most;
}
// The zone's lamp with a picture nearest to a flame, within 2 units; null: none.
inline const LampPlace *lamp_place_at(const LampPlaces & zone, float x, float y, float z) {
    const LampPlace *best = nullptr; float least = 4.f;
    for (const LampPlace &p : zone) {
        if (p.alone()) continue;
        const float dx = p.x * .1f - x, dy = p.y * .1f - y, dz = p.z * .1f - z, d = dx * dx + dy * dy + dz * dz;
        if (d <= least) { least = d; best = &p; }
    }
    return best;
}
// (a listed lamp's light reaches two units more than it is strong)
inline float lamp_place_reach(float strength) { return strength + 2.f; }
// A model's name as the game holds it: 16 characters, spaces after it.
inline bool lamp_model_named(const char *name, const char *held) {
    const size_t n = std::strlen(name);
    return !std::strncmp(name, held, n) && (n == 16 || held[n] == ' ' || held[n] == 0);
}
}
