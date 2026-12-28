#pragma once
// The moon's light by the day and the phase, without Windows. Offline test: tests/look-settings-test.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xi12::native {
// The moon as the game shows it. The game tints its moon's picture from a table of eight colours, one a day of the week
// (effect op 0x4E; the same in the zones looked at), over the first game minute of the day, and picks the picture by the
// phase: 84 days round, new on day 4, full on day 46 (its own percent). `seconds`: the game's clock (server time).
struct MoonLook {
    float colour[3]{1, 1, 1};   // the picture's tint, 0x80 as 1
    float lit = 1;              // how much of the moon is lit: 0 new, 1 full
};
inline float moon_lit_share(float day) {   // `day`: 0 to 84
    const float from_new = std::fabs(day - 4.f), round = from_new > 42.f ? 84.f - from_new : from_new;
    return round / 42.f;
}
inline void moon_day_colour(uint32_t weekday, float out[3]) {
    // Fire, Earth, Water, Wind, Ice, Lightning, Light, Dark: red, amber, blue, green, cyan, violet, white, near black.
    static constexpr uint8_t kDays[8][3]{{0x80, 0x46, 0x46}, {0x80, 0x76, 0x46}, {0x46, 0x46, 0x80}, {0x46, 0x80, 0x46},
                                         {0x46, 0x80, 0x80}, {0x64, 0x46, 0x80}, {0xb2, 0xb2, 0xb2}, {0x1e, 0x1e, 0x1e}};
    for (int i = 0; i < 3; ++i) out[i] = float(kDays[weekday & 7][i]) / 128.f;
}
inline MoonLook moon_look(uint32_t seconds) {
    MoonLook m;
    const uint32_t day = seconds / 3456, weekday = day % 8;
    const float into = float(seconds % 3456);
    float before[3], now[3];
    moon_day_colour(weekday + 7, before);
    moon_day_colour(weekday, now);
    const float t = (std::min)(1.f, into / 2.4f);   // (a game minute)
    for (int i = 0; i < 3; ++i) m.colour[i] = before[i] + (now[i] - before[i]) * t;
    m.lit = moon_lit_share(float(day % 84) + into / 3456.f);
    return m;
}
// What that moon does to the night's light: factors on the moon's own light and on the light from the night sky.
// `phase` (0 to 1): how far its brightness follows the phase and the dark day's moon; `tint` (0 to 1): its colour, at an
// even brightness and faint even at 1. `soft`: how much of the moon's light then comes from the whole sky: starlight, which
// casts no shadow.
struct MoonFactors { float moon[3]{1, 1, 1}, sky = 1, soft = 0; };
inline MoonFactors moon_factors(const MoonLook &m, float phase, float tint) {
    MoonFactors f;
    const float shown = (std::max)(0.f, (std::min)(1.f, m.lit)), lit = std::pow(shown, 0.8f), dark = 1.f - shown;
    const float peak = (std::max)(m.colour[0], (std::max)(m.colour[1], m.colour[2]));
    // (a coloured day's moon as bright as any, the white one a little brighter, the dark one half)
    const float picture = peak > 1.f ? 1.1f : 1.f + 0.65f * (peak - 1.f);
    const float gives = (0.3f + 0.9f * lit) * picture;        // full 1.2, half 0.8, new 0.3
    const float sky = 0.85f + 0.2f * lit * picture;           // the sky keeps the night playable
    const float level = 0.2126f * m.colour[0] + 0.7152f * m.colour[1] + 0.0722f * m.colour[2];
    f.sky = 1.f + (sky - 1.f) * phase;
    f.soft = 0.75f * dark * dark * dark * phase;
    for (int i = 0; i < 3; ++i) {
        const float hue = level > 0.01f ? m.colour[i] / level : 1.f;
        f.moon[i] = (1.f + (gives - 1.f) * phase) * (1.f + (hue - 1.f) * 0.12f * tint);
    }
    return f;
}
// Moonlight looks pale: the eye sees little colour by it, and the zones' own is a strong violet that turns white sand neon.
// The factors that take a part of a light's colour out, its brightness kept.
inline void moon_pale(const float light[3], float tint, float out[3]) {
    const float level = 0.2126f * light[0] + 0.7152f * light[1] + 0.0722f * light[2];
    for (int i = 0; i < 3; ++i) out[i] = light[i] > 0.01f ? 1.f + (level / light[i] - 1.f) * 0.4f * tint : 1.f;
}
// Grey skies: how much of the sun's or moon's light a weather (its folder's name in the zone's files) hands to the whole
// sky. 0: a clear one, or one whose sky stays open.
inline float weather_dull(uint32_t name) {
    struct Dull { char name[5]; float share; };
    static constexpr Dull kDull[]{{"clod", .85f}, {"mist", .9f}, {"rain", .92f}, {"squl", .95f}, {"dust", .7f}, {"sand", .88f}, {"wind", .3f},
                                  {"stom", .5f}, {"snow", .92f}, {"bliz", .97f}, {"thdr", .85f}, {"bolt", .92f}, {"fogd", .9f}, {"dark", .6f}};
    for (const Dull &w : kDull)
        if (name == (uint32_t(uint8_t(w.name[0])) | uint32_t(uint8_t(w.name[1])) << 8 | uint32_t(uint8_t(w.name[2])) << 16 | uint32_t(uint8_t(w.name[3])) << 24))
            return w.share;
    return 0.f;
}
} // namespace xi12::native
