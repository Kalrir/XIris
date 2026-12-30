#pragma once
// (local zonecull wx54) The light strips in the ceilings of the Grand Palace of Hu'Xzoi and the Garden of Ru'Hmet. The game has
// no light at them: it paints them white and lights the halls by one fixed light straight down, which burns the floors
// out and leaves the walls dark, and, turned down, leaves all of it flat. Each strip is lit here as what it is, in lights
// along it, and the fixed light is held down there (kStripFill, look_frame.inl). Made by a tool from the zone files
// (glow_strips.inl); coordinates as the game has them (+y down).
#include <cstddef>
#include <cstdint>
namespace xi12::native {
struct GlowStrip { int16_t x, y, z; uint8_t strength; };   // tenths of a unit; halves
struct GlowStripZone { int16_t zone; uint16_t first, count; };
inline constexpr GlowStrip kGlowStrips[]{
#define GLOW_STRIP_ROWS
#include "glow_strips.inl"
#undef GLOW_STRIP_ROWS
};
inline constexpr GlowStripZone kGlowStripZones[]{
#define GLOW_STRIP_ZONES
#include "glow_strips.inl"
#undef GLOW_STRIP_ZONES
};
struct GlowStrips {
    const GlowStrip *first = nullptr; size_t count = 0;
    const GlowStrip *begin() const { return first; }
    const GlowStrip *end() const { return first + count; }
};
inline GlowStrips glow_strips_in(int zone) {
    for (const GlowStripZone &z : kGlowStripZones) if (z.zone == zone) return {kGlowStrips + z.first, z.count};
    return {};
}
// The zone's fixed light where its strips give theirs: this share of it (times Cave Brightness).
inline constexpr float kStripFill = 0.4f;
// And of the light the walls send back and forth: in the narrow white passages nearly all of it came back each time, and it
// grew by itself until they were burnt out.
inline constexpr float kStripBack = 0.8f;
// A strip's light: the dial on its strength, its reach, how wide a light it is (its shadows' edges), how far under
// the ceiling it hangs, and its colour: the yellow-green of the game's fixed light there, which the bluish paint of the walls is made for.
inline constexpr float kStripPower = 0.42f, kStripReach = 40.f, kStripWidth = 3.f, kStripDrop = 0.6f, kStripColour[3]{1.f, 0.96f, 0.86f};
// The most of its colour a strip gives a surface near it (255ths, lamp_most; the Lamps dial comes on top). Each light stands for a
// whole length of strip, so by the wall beside it a point's light burnt a white spot with nothing there to give it. Held this
// low, all within some 11 units of a strong one is lit evenly, and the floor, farther off, as before.
inline constexpr unsigned char kStripPeak = 45;
// Where many strong strips hang close together (the Garden's tall halls), their lights added up to white all the same: past this
// many at their most on one spot, each is held lower in proportion (nearly every other place has 2 to 3).
inline constexpr float kStripCrowd = 2.9f;
inline unsigned char strip_peak(const GlowStrips &all, const GlowStrip &s) {
    float crowd = 0;
    for (const GlowStrip &o : all) {   // (as on a wall 4 units from it)
        const float x = (s.x - o.x) * .1f, y = (s.y - o.y) * .1f, z = (s.z - o.z) * .1f, d2 = x * x + y * y + z * z + 16;
        if (d2 >= kStripReach * kStripReach) continue;
        const float share = o.strength * .5f * kStripPower / d2 / (kStripPeak / 255.f);
        crowd += share < 1 ? share : 1;
    }
    return crowd > kStripCrowd ? static_cast<unsigned char>(kStripPeak * kStripCrowd / crowd + .5f) : kStripPeak;
}
// (wx56) The rooms' paint under them. kStripGlare: how much of the brightness painted over the neutral grey is taken out: the
// game lays white shafts of light over the walls under the strips, which our light then lit once more, to far past white.
// kStripPearl: how much colour is taken out of the pale mother-of-pearl (its patches of green and pink showed twice as strong
// on the shaded walls as the game's flat light shows them, like oil on water); dark and strongly coloured parts keep theirs.
inline constexpr float kStripGlare = 1.f, kStripPearl = 0.5f;
}
