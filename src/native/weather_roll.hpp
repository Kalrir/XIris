#pragma once
// (local zonecull wx55) Chance in how rain, frost and sand gather: each character their own pattern, and a new one each time the
// weather starts on them anew (WeatherCoat::turn). look_weather.inl says whose turn it is; the body's draws hand the roll
// to the lamp surface (pipeline.cpp's emit_sun_term_ps).
#include <cstdint>
namespace xi12::native {
struct WeatherRolls { uint32_t player = 0, mine = 0, others = 0; };   // your character's server id, their roll, everyone else's
inline WeatherRolls weather_rolls;
inline uint32_t weather_mix(uint32_t a, uint32_t b) {
    uint64_t h = (uint64_t(a) << 32 | b) + 0x9E3779B97F4A7C15ull;
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull, h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    return uint32_t(h ^ (h >> 31));
}
// A body's roll: [0] and [3] where in the noise its patterns lie, [1] a little more or less of it all over, [2] how unevenly
// it lies from one part of the body to another.
struct WeatherRoll { bool on = false; float at[4]{}; };
inline WeatherRoll weather_roll(uint32_t entity) {
    WeatherRoll r;
    const uint32_t own = entity && entity == weather_rolls.player ? weather_rolls.mine : weather_rolls.others;
    const auto part = [&](uint32_t n) { return float(weather_mix(weather_mix(entity, own), n) >> 8) / 16777216.f; };
    r.on = true;
    r.at[0] = 3.f + 60.f * part(1), r.at[1] = 0.2f * part(2) - 0.1f, r.at[2] = 0.35f + 0.45f * part(3), r.at[3] = 3.f + 60.f * part(4);
    return r;
}
inline WeatherRoll roll_drawn;   // the body's being drawn (OwnedActorRenderer::render; the render thread's)
}
