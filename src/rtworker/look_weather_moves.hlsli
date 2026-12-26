// (local zonecull weather) What the falling weather's movement goes through, one text for the shader (look_weather.hlsl) and
// for C++ (weather_state.hpp wraps the sums; tests/weather-state-test.cpp steps them across each wrap). The movement is
// summed up on the CPU and wrapped at kMovedWrap units, the clock at kClockWrap seconds, so a float holds them finely
// enough. Nothing may show the wrap, so everything that takes them repeats over it a whole number of times:
//   each box of drops and each noise's scale divides kMovedWrap, and a noise's lattice repeats after as many cells;
//   each drop falls at its own speed, a whole number of 32nds of the rain's: 4608 / 32 = 144, a multiple of every box (16,
//   48, 12, 36) and of every streak's height;
//   what turns with the clock turns a whole number of times in its hour, each overtone too.
// So a new size here must divide 144 (what falls) or 4608 (what the wind alone carries).
#ifndef LOOK_WEATHER_MOVES
#define LOOK_WEATHER_MOVES
#ifdef __cplusplus
#include <cmath>
#include <cstdint>
#define WEATHER_FN inline
namespace xi12::weather_moves {
typedef uint32_t uint;
using std::floor;
inline float frac(float v) { return v - floor(v); }
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
#else
#define WEATHER_FN
#endif
static const float kMovedWrap = 4608, kClockWrap = 3600;
static const float kRainBoxNear = 16, kRainBoxFar = 48, kSnowBoxNear = 12, kSnowBoxFar = 36;

WEATHER_FN uint mix(uint x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
WEATHER_FN float unit(uint x) { return float(x >> 8) / 16777216.0f; }
WEATHER_FN float cell(int x, int z) { return unit(mix(uint(x) * 73856093u ^ uint(z) * 19349663u)); }
// (a noise's lattice point: its x and z already multiplied, a shorter hash: a full-screen pass asks for 16 of them a pixel)
WEATHER_FN float knot(uint x, uint z) { uint h = x ^ z; h ^= h >> 15; h *= 0x846ca68bu; return float((h ^ (h >> 16)) >> 8) / 16777216.0f; }
// Smooth noise that repeats after mask + 1 cells (a power of two) each way.
WEATHER_FN float noise_flat(float x, float z, int mask) {
    const float ix = floor(x), iz = floor(z), fx = x - ix, fz = z - iz, ux = fx * fx * (3 - 2 * fx), uz = fz * fz * (3 - 2 * fz);
    const uint x0 = uint(int(ix) & mask) * 73856093u, x1 = uint((int(ix) + 1) & mask) * 73856093u;
    const uint z0 = uint(int(iz) & mask) * 19349663u, z1 = uint((int(iz) + 1) & mask) * 19349663u;
    return lerp(lerp(knot(x0, z0), knot(x1, z0), ux), lerp(knot(x0, z1), knot(x1, z1), ux), uz);
}
WEATHER_FN float noise_deep(float x, float y, float z, int mask, int mask_y) {
    const float iy = floor(y), fy = y - iy, uy = fy * fy * (3 - 2 * fy);
    const float ix = floor(x), iz = floor(z), fx = x - ix, fz = z - iz, ux = fx * fx * (3 - 2 * fx), uz = fz * fz * (3 - 2 * fz);
    const uint x0 = uint(int(ix) & mask) * 73856093u, x1 = uint((int(ix) + 1) & mask) * 73856093u;
    const uint z0 = uint(int(iz) & mask) * 19349663u, z1 = uint((int(iz) + 1) & mask) * 19349663u;
    const uint y0 = uint(int(iy) & mask_y) * 83492791u, y1 = uint((int(iy) + 1) & mask_y) * 83492791u;   // (added to z's)
    return lerp(lerp(lerp(knot(x0, z0 + y0), knot(x1, z0 + y0), ux), lerp(knot(x0, z1 + y0), knot(x1, z1 + y0), ux), uz),
                lerp(lerp(knot(x0, z0 + y1), knot(x1, z0 + y1), ux), lerp(knot(x0, z1 + y1), knot(x1, z1 + y1), ux), uz), uy);
}
// A drop's or flake's own speed, as a share of the rain's or snow's, by its hash k (0 to 1): 27 to 37 and 24 to 40 32nds.
WEATHER_FN float speed_rain(float k) { return (27 + floor(k * 11)) / 32; }
WEATHER_FN float speed_snow(float k) { return (24 + floor(k * 17)) / 32; }
// Where it is along one axis from the box's middle (within half a box): its hash h, moved, wrapped round the box.
WEATHER_FN float in_box(float h, float moved, float middle, float box) { return (frac((h * box + moved - middle) / box) - 0.5f) * box; }
// Slow gusts over the ground: sheets of thicker and thinner rain some 18 units wide, carried by the wind.
WEATHER_FN float gust_at(float x, float z, float moved_x, float moved_z) { return 0.45f + 1.1f * noise_flat((x - moved_x) / 18, (z - moved_z) / 18, 255); }
// The wind's own fronts over the land (0 to 1), some 36 units from one to the next, carried by the wind: trees bend as one
// passes (native/scene_wind.cpp), and the leaves and dust in it are thicker (look_weather.hlsl). `moved`: the flakes'.
WEATHER_FN float front_at(float x, float z, float moved_x, float moved_z) {
    const float v = 0.65f * noise_flat((x - moved_x) / 36, (z - moved_z) / 36, 127) + 0.35f * noise_flat((x - moved_x) / 9, (z - moved_z) / 9, 511);
    const float t = v < 0.3f ? 0.0f : v > 0.7f ? 1.0f : (v - 0.3f) / 0.4f;
    return t * t * (3 - 2 * t);
}
// Dust's grain along the ground: thin threads a half unit wide in broader ones of 2.25.
WEATHER_FN float dust_grain(float x, float z) { return 0.7f * noise_flat(x / 0.5625f, z / 0.5625f, 8191) + 0.3f * noise_flat(x / 2.25f + 11, z / 2.25f + 5, 2047); }
// How fast a tree quivers in the wind (radians a second) by its hash: 1.2 to 2.2 times a second.
WEATHER_FN float quiver_rate(float k) { return (4320 + floor(k * 3600)) * (6.2831853f / 3600); }
// How fast a plant swings about (radians a second) by its height and hash: grass some 1 to 1.7 times a second, a tall tree
// once in three or four seconds.
WEATHER_FN float swing_rate(float tall, float k) { return floor((4600 + 3200 * k) / (1 + 0.3f * tall)) * (6.2831853f / 3600); }
// The far veil's sheets at a point less the movement: the rain's long and upright, the snow's in two sizes.
WEATHER_FN float sheet_rain(float x, float y, float z) { return noise_deep(x / 9, y / 72, z / 9, 511, 63); }
WEATHER_FN float sheet_snow(float x, float y, float z) { return 0.65f * noise_deep(x / 9, y / 4.5f, z / 9, 511, 1023) + 0.35f * noise_deep(x / 4.5f + 7, y / 2.25f + 7, z / 4.5f + 7, 1023, 2047); }
// (local zonecull wx38) ... and one size of them alone, for the haze's places along the way (look_weather.hlsl, veil_ps).
WEATHER_FN float puff_snow(float x, float y, float z, bool fine) {
    return fine ? noise_deep(x / 4.5f + 7, y / 2.25f + 7, z / 4.5f + 7, 1023, 2047) : noise_deep(x / 9, y / 4.5f, z / 9, 511, 1023);
}
// The far streaks' grid on ring k (0 to 2): a cell's height, and the row a height lies in once the rows repeat (144 units).
WEATHER_FN float streak_tall(bool snowing, uint k) { return snowing ? (k == 0 ? 0.375f : k == 1 ? 0.6f : 1.0f) : (k == 0 ? 2.25f : k == 1 ? 3.6f : 6.0f); }
WEATHER_FN float streak_rows(bool snowing, uint k) { return snowing ? (k == 0 ? 384.0f : k == 1 ? 240.0f : 144.0f) : (k == 0 ? 64.0f : k == 1 ? 40.0f : 24.0f); }   // (144 over it)
WEATHER_FN int streak_row(float v, float rows) { const float row = floor(v); return int(row - rows * floor(row / rows)); }
// How fast a flake sways and tumbles (radians a second) by its hash. The sway's rate is a multiple of ten turns an hour, so
// its overtones at 2.3, 1.7 and 0.8 of it are whole numbers of turns too.
WEATHER_FN float sway_rate(float k) { return (40 + floor(k * 63)) * (10 * 6.2831853f / 3600); }
WEATHER_FN float tumble_rate(float k) { return (1146 + floor(k * 2292)) * (6.2831853f / 3600); }
// A splash's lives in an hour (0.22 to 0.36 seconds each).
WEATHER_FN uint splash_lives(float k) { return uint(10000 + floor(k * 6400)); }
#ifdef __cplusplus
}
#endif
#undef WEATHER_FN
#endif
