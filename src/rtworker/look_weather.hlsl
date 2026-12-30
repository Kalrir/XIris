// (local zonecull weather, step 2) Rain, snow and lightning over the finished result (look_weather.hpp says when and why
// after the grain remover): raster draws at the result's size, blended onto it. No simulation: a drop's place is a hash of
// its number plus how far the rain has moved (weather_state.hpp sums it up), wrapped round a box ahead of the eye, so
// drops keep their places in the world as the camera walks and turns. What each draw takes:
//   flash_ps   (all pixels, only while a flash stands) the picture times 1 + the flash, by how open each point is to the sky
//   glow_ps    (the same) the clouds lit from within, which by night are too dark to show it by themselves
//   bolt_*     the lightning bolt's pieces, far off, behind whatever scenery is nearer
//   veil_ps    (all pixels) far rain or snow: a haze by distance in drifting sheets, and streaks on three rings round the eye
//   splash_*   where drops land, on the rain map's own heights: rings lying on the ground or the water, and spray
//   rain_*, snow_*  the drops and flakes near and middling
// Colours are the picture's own (as the game's, not linear), premultiplied: a drop goes some way toward the sky's colour,
// so it shows bright over dark scenery and hardly at all over a bright sky.
cbuffer job : register(b0) {
    row_major float4x4 to_clip;      // world to the result's clip space, now (no camera shift)
    row_major float4x4 to_clip_was;  // ... an exposure ago (a drop's streak runs between the two)
    float4 eye;                      // the eye; w: pixels a unit covers at distance 1
    float4 ahead;                    // the way the camera looks; w: a clock (seconds)
    float4 ray_x, ray_y, ray_z;      // a pixel's way at view distance 1: z + x * ndc.x + y * ndc.y
    float4 screen;                   // the result's width and height; one over them
    float4 picture;                  // the depth's width and height as drawn; over the result's; w: 1 the rain map holds this zone
    float4 depth_map;                // the depth buffer to view distance (look_common.hlsli's view_w)
    float4 rain, rain_at;            // rain: how much (0 to 1), its fall (units a second), its streak's seconds, near drops; its movement summed up
    float4 snow, snow_at;            // the same for snow (rain_at.w, snow_at.w: the wind's x and z without its gusts)
    float4 wind;                     // x, z of the wind (units a second); z: the veil (0 to 1); w: parts (WeatherParts bits)
    float4 sky;                      // the sky's colour round the eye as drops take it; w: 0 night to 1 day
    float4 sun, sun_to;              // the sun's or moon's colour; toward it
    float4 haze;                     // the colour far rain fades into (the game's own fog)
    float4 flash;                    // x: how much a flash adds to the picture (0: none), y: the flash itself (0 to 1), z, w: the bolt's way (world x, z)
    float4 bolt;                     // x: how bright it stands; y: its distance; z: the light a flash adds to the clouds
    float4 water_box[16];            // the water's pieces: min x, min z, max x, max z
    float4 water_height[4];          // their heights, one a component
    uint4 counts;                    // x: water pieces; y: splashes
    float4 blown;                    // x: leaves and straw (0 to 1); y: dust (0 to 1); z: near leaves; w: dust that fills the air (0 to 1)
    float4 dust;                     // the dust's colour in this light
    float4 flake_at, flake_wind;     // the flakes' own movement summed up, w: their fall; x, y: their wind (only what blows across the look), z, w: the same, slower
};
#include "look_weather_moves.hlsli"  // (all that takes the movement or the clock: each repeats over its wrap)
#include "look_lamps.hlsli"          // (b1: the job's lamps by world column, as the picture takes them)
StructuredBuffer<uint4> rain_cells : register(t0);   // the rain map (look_bounce.hlsl's rain_map: key, solid, first, flags)
struct Piece { float3 a; float light; float3 b; float width; };
StructuredBuffer<Piece> bolt_pieces : register(t1);
Texture2D<float> depth : register(t2);
Texture2DArray<uint2> surface : register(t3);   // our scenery's surface (scenery_renderer.cpp's ps_sun_own: its exact view distance; its roughness by its material in 63rds in the lowest bits)
static const float TAU = 6.2831853;

float4 four(uint i, uint salt) {
    const uint a = mix(i * 2654435761u + salt), b = mix(a + 0x9E3779B9u), c = mix(b + 0x9E3779B9u), d = mix(c + 0x9E3779B9u);
    return float4(unit(a), unit(b), unit(c), unit(d));
}
float noise(float2 x) { return noise_flat(x.x, x.y, 0xFFFF); }
// The view distance of the scenery at a pixel of the result (the sky: very far).
float scene_w(float2 at) {
    const float d = depth[min(uint2(at * picture.z), uint2(picture.xy) - 1)];
    return d >= 1 ? 1e6 : min(depth_map.x / (d - depth_map.y), 1e6);
}
// The rain map's cell at a world point: the first thing seen from above and the first solid one (1e30: nothing). With no
// map a buffer of zeros as large stands in (look_weather.cpp): never read past its end, and nothing known there.
bool cell_at(float2 xz, out float first, out float solid) {
    const int2 c = int2(floor(xz * 2));
    const uint4 v = rain_cells[(uint(c.x) & 255) + (uint(c.y) & 255) * 256];
    first = asfloat(v.z), solid = asfloat(v.y);
    return picture.w > 0 && (v.w & 1) && v.x == ((uint(c.x) & 0xFFFF) | ((uint(c.y) & 0xFFFF) << 16));
}
// The lamps' light in the air at a point (a share of what a surface there would take), for drops and flakes.
float3 lamp_light(float3 p) {
    float3 sum = 0;
    const LampWalk w = lamp_walk(p);
    const uint most = min(w.count, 12);
    for (uint k = 0; k < most; ++k) {
        const uint i = lamp_of(w, k);
        if (lamp_dial(i) == 0) continue;   // (a light for the meters alone, or the lamps are off)
        const float3 to = lamp_at[i].xyz - p;
        const float near = saturate(1 - dot(to, to) / max(lamp_at[i].w * lamp_at[i].w, 1e-3));
        sum += lamp_colour[i].rgb * near * near;
    }
    return min(sum, 1);
}
struct Drawn {
    float4 at : SV_Position;
    noperspective float2 uv : TEXCOORD0;         // pixels from the middle: across, along
    nointerpolation float4 colour : TEXCOORD1;   // premultiplied light and, w, how much it covers
    nointerpolation float4 shape : TEXCOORD2;    // half its width and length (pixels), its view distance, its softness (pixels)
    nointerpolation float kind : TEXCOORD3;
};
Drawn nothing() { Drawn o = (Drawn)0; o.at = float4(-2, -2, -2, 1); return o; }
float2 corner(uint v) { return float2(v & 1 ? 1 : -1, v & 2 ? 1 : -1); }
// A capsule from pixel a to pixel b, `half` wide each side with `soft` pixels of edge.
Drawn capsule(uint v, float2 a, float2 b, float radius, float soft, float w, float4 colour, float kind) {
    const float2 way = b - a;
    const float len = length(way);
    const float2 along = len > 1e-3 ? way / len : float2(0, 1), across = float2(-along.y, along.x);
    const float2 c = corner(v), size = float2(radius + soft + 0.5, 0.5 * len + radius + soft + 0.5);
    const float2 px = 0.5 * (a + b) + across * c.x * size.x + along * c.y * size.y;
    Drawn o;
    o.at = float4(px.x * screen.z * 2 - 1, 1 - px.y * screen.w * 2, 0.5, 1);
    o.uv = c * size;
    o.colour = colour;
    o.shape = float4(radius, 0.5 * len, w, soft);
    o.kind = kind;
    return o;
}
float2 pixel(float4 c) { return float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) * screen.xy; }
// A falling thing's place: its number's hash, moved with the rain, wrapped round a box `box` wide ahead of the eye;
// `edge` fades it out toward the box's sides, so nothing pops in.
float3 wrapped(float3 h, float3 moved, float box, float lead, out float edge) {
    const float3 middle = eye.xyz + ahead.xyz * lead;
    const float3 off = float3(in_box(h.x, moved.x, middle.x, box), in_box(h.y, moved.y, middle.y, box), in_box(h.z, moved.z, middle.z, box));
    const float3 a = abs(off) / (0.5 * box);
    edge = saturate((1 - max(a.x, max(a.y, a.z))) * 6);
    return middle + off;
}
float gusts(float2 xz) { return snow.x > rain.x ? gust_at(xz.x, xz.y, snow_at.x, snow_at.z) : gust_at(xz.x, xz.y, rain_at.x, rain_at.z); }
// The two ends of a streak in pixels, and whether any of it can be seen (`rim` pixels round the picture count). Asked first:
// most of a box lies beside or behind the camera, and the gusts, the rain map and the lamps are the dear part.
bool on_screen(float3 p, float3 was, float least, float rim, out float2 a, out float2 b, out float w) {
    const float4 c0 = mul(float4(p, 1), to_clip), c1 = mul(float4(was, 1), to_clip_was);
    a = b = 0, w = c0.w;
    if (c0.w < least || c1.w < least) return false;
    a = pixel(c0), b = pixel(c1);
    return max(a.x, b.x) >= -rim && min(a.x, b.x) <= screen.x + rim && max(a.y, b.y) >= -rim && min(a.y, b.y) <= screen.y + rim;
}

Drawn rain_vs(uint v : SV_VertexID, uint i : SV_InstanceID) {
    const bool far = i >= uint(rain.w);
    const float4 h = four(i, far ? 7u : 3u), k = four(i, 11u);
    const float box = far ? kRainBoxFar : kRainBoxNear;
    // (each drop its own speed: big ones fall faster; the wind carries them alike)
    const float speed = speed_rain(k.x);
    float edge;
    const float3 p = wrapped(h.xyz, float3(rain_at.x, rain_at.y * speed, rain_at.z), box, far ? 20 : 5.6, edge);
    const float3 vel = float3(wind.x, rain.y * speed, wind.y);
    float2 a, b;
    float w;
    if (!on_screen(p, p - vel * rain.z, 0.35, 20, a, b, w)) return nothing();
    const float g = gusts(p.xz);
    if (h.w > g) return nothing();
    float first, solid;
    if (cell_at(p.xz, first, solid)) {
        if (p.y > solid || (p.y > first && k.y > 0.25)) return nothing();   // (under a roof; leaves let a few through)
    }
    // Its width: 9 to 18 thousandths of a unit (wider than a real drop: by day a true one is lost on a game's picture, seen
    // 2026-12-22), never drawn under half a pixel each side; what it would lack is taken off its light, so far drops thin
    // out evenly instead of flickering. Within 2 units it goes out of focus.
    const float real = 0.5 * lerp(0.009, 0.018, k.z * k.z) * eye.w / w;
    const float blur = max(0, 2.2 - w) * 2.2;
    const float radius = max(real, 0.5) + blur;
    const float thin = min(real / 0.5, 1) * (real + 0.6) / (real + 0.6 + blur);
    const float len = length(b - a);
    // (a longer streak spreads the same drop thinner)
    const float spread = saturate(1.25 - 0.25 * len / max(rain.y * rain.z * eye.w / w, 1));
    const float near = smoothstep(0.8, 2.6, w), fade = far ? smoothstep(5, 9, w) : 1;
    float cover = 0.8 * lerp(0.45, 1, k.w) * thin * spread * near * fade * edge * saturate((g - h.w) * 5);
    if (cover < 0.004) return nothing();
    // Its light: the sky behind it turned and gathered (a little brighter than the sky's own middle), the sun or moon,
    // more toward it, the lamps near it, and a flash.
    const float3 view = normalize(p - eye.xyz);
    const float toward = pow(saturate(dot(view, sun_to.xyz)), 4);
    // (water takes a sky's light, less of its hue: under Jugner's violet sky the streaks came out blue)
    float3 light = lerp(dot(sky.rgb, float3(0.2126, 0.7152, 0.0722)), sky.rgb, 0.3) * 1.3 + lerp(0.1, 0.12, sky.w) + sun.rgb * (0.06 + 0.35 * toward);
    light += flash.y * float3(0.5, 0.55, 0.65);
    const float3 glow = lamp_light(p) * 0.75;
    return capsule(v, a, b, radius, 0.75 + 0.5 * blur, w, float4(cover * min(light + glow, 1), cover * 0.9), 0);
}
Drawn snow_vs(uint v : SV_VertexID, uint i : SV_InstanceID) {
    const bool far = i >= uint(snow.w);
    const float4 h = four(i, far ? 23u : 19u), k = four(i, 29u);
    const float box = far ? kSnowBoxFar : kSnowBoxNear;
    const float speed = speed_snow(k.x);
    // It sways as it falls, each its own way, less in a strong wind.
    const float blow = length(wind.xy), calm = 1 / (1 + 0.25 * blow);
    const float t = ahead.w * sway_rate(k.y) + k.z * TAU;
    const float3 sway = float3(sin(t) + 0.4 * sin(2.3 * t + 1), 0.15 * sin(1.7 * t), cos(0.8 * t + 2 * k.w)) * (0.12 + 0.2 * k.w) * (0.4 + 0.6 * calm);
    float edge;
    const float3 p = wrapped(h.xyz, float3(flake_at.x, flake_at.y * speed, flake_at.z), box, far ? 14 : 4.2, edge) + sway;
    // (local zonecull wx24: none of the wind along the look, or a blizzard streams out of one point: look_weather.cpp)
    const float3 vel = float3(flake_wind.x, flake_at.w * speed, flake_wind.y);
    float2 a, b;
    float w;
    if (!on_screen(p, p - vel * snow.z, 0.3, 30, a, b, w)) return nothing();
    const float g = gusts(p.xz);
    if (h.w > g) return nothing();
    float first, solid;
    if (cell_at(p.xz, first, solid) && p.y > first) return nothing();
    // Flakes 3 to 8 hundredths of a unit across, most of them small, turning edge on as they tumble; the nearest go soft
    // and large, as out of focus, and faint.
    const float tumble = 0.72 + 0.28 * sin(ahead.w * tumble_rate(k.x) + k.y * TAU);
    const float real = 0.5 * lerp(0.028, 0.08, k.w * k.w * k.w) * tumble * eye.w / w;
    const float blur = max(0, 2.6 - w) * 5;
    const float radius = max(real, 0.55) + blur;
    const float thin = pow(min(real / 0.55, 1), 1.5) * pow((real + 1) / (real + 1 + blur), 1.4);
    const float len = length(b - a), spread = 2 * radius / (2 * radius + 0.6 * len);
    const float cover = 0.9 * lerp(0.6, 1, k.z) * thin * spread * smoothstep(0.35, 1, w) * (far ? smoothstep(3.5, 7, w) : 1) * edge * saturate((g - h.w) * 5);
    if (cover < 0.004) return nothing();
    // White, in the light of the sky and the sun or moon, never brighter than the sky's own white by much; lamps, a flash.
    // (each its own shade: over snow in the light, itself white, the darker ones are what shows)
    // (by night lighter than the sky alone makes them: under the moon the snow on the ground is, and they showed as grey specks)
    float3 light = (max(sky.rgb * 1.3, dot(sky.rgb, 0.43) + lerp(0.27, 0.04, sky.w)) + sun.rgb * lerp(0.55, 0.3, sky.w)) * lerp(0.74, 1.12, k.x);
    light += flash.y * 0.4;
    const float3 glow = lamp_light(p) * 0.8;
    return capsule(v, a, b, radius, 0.6 + 0.8 * blur + 0.7 * real, w, float4(cover * min(light + glow, 1), cover), 1);
}
// The way the wind blows, without its gusts.
float2 downwind() { const float2 v = float2(rain_at.w, snow_at.w); return v / max(length(v), 1e-3); }
// (step 3) What a strong wind carries: leaves, torn off the trees and bushes that stand upwind (a cut-out over the ground
// in the rain map: no tree, no leaves), and bits of straw low over the ground anywhere. They go with the snow's movement.
Drawn leaf_vs(uint v : SV_VertexID, uint i : SV_InstanceID) {
    const bool far = i >= uint(blown.z);
    const float4 h = four(i, far ? 53u : 47u), k = four(i, 59u), m = four(i, 61u);
    const float box = far ? kSnowBoxFar : kRainBoxNear;
    const float t = ahead.w * sway_rate(k.x) * 2 + k.y * TAU;
    const float3 swirl = float3(sin(t) + 0.4 * sin(2 * t + 1), 0.7 * sin(t + 2 * k.z), cos(t)) * (0.15 + 0.35 * k.z);
    float edge;
    const float3 p = wrapped(h.xyz, float3(snow_at.x, snow_at.y * speed_snow(k.x), snow_at.z), box, far ? 15 : 6, edge) + swirl;
    float2 a, b;
    float w;
    if (!on_screen(p, p, 0.5, 30, a, b, w)) return nothing();
    float first, solid;
    if (!cell_at(p.xz, first, solid) || solid > 1e29 || p.y > solid - 0.03) return nothing();   // (under the ground or a roof)
    const float front = front_at(p.x, p.z, snow_at.x, snow_at.z), high = solid - p.y;
    const bool straw = m.x < 0.4;
    float much = 0.25 + 0.75 * front;
    if (straw) much *= saturate(1.2 - high / (0.4 + 2.2 * m.y * m.y));
    else {
        const float2 up = downwind();
        float from = 0;
        [unroll] for (uint q = 0; q < 4; ++q) {
            const float off = (q + m.z) * 6;
            float leaf, under;
            if (!cell_at(p.xz - up * off, leaf, under) || under > 1e29) continue;
            // (off a tree: anywhere under its top, thinner further off; off a bush or tall grass: low, and near it)
            const float tall = under - leaf;
            if (tall > 1.2) from = max(from, (p.y > leaf - 0.6 ? 1 : 0) * (1 - 0.7 * off / 24));
            else if (tall > 0.15) from = max(from, 0.5 * saturate(1.5 - high) * saturate(1.3 - off / 9));
        }
        much *= from;
    }
    if (m.w > much) return nothing();
    // It tumbles: its long way turns about, and it shows its face and its edge by turns.
    const float turn = ahead.w * tumble_rate(k.z) + m.y * TAU, nod = ahead.w * tumble_rate(k.y) + m.z * TAU;
    const float size = straw ? lerp(0.03, 0.065, k.w) : lerp(0.055, 0.12, k.w * k.w);
    const float3 along = float3(cos(turn), 0.6 * sin(nod), sin(turn)) * 0.5 * size;
    if (!on_screen(p - along, p + along, 0.5, 30, a, b, w)) return nothing();
    const float real = 0.5 * size * (straw ? 0.16 : 0.12 + 0.34 * abs(sin(nod))) * eye.w / w;
    const float blur = max(0, 1.8 - w) * 4, radius = max(real, 0.5) + blur;
    const float cover = 0.95 * min(real / 0.5, 1) * pow((real + 1) / (real + 1 + blur), 1.4) * smoothstep(0.5, 1.4, w) * (far ? smoothstep(4, 8, w) : 1) * edge * saturate((much - m.w) * 8);
    if (cover < 0.01) return nothing();
    const float3 green = float3(0.36, 0.44, 0.17), yellow = float3(0.62, 0.52, 0.22), brown = float3(0.42, 0.29, 0.16);
    const float3 own = straw ? lerp(float3(0.66, 0.58, 0.36), float3(0.45, 0.4, 0.26), k.y) : h.w < 0.55 ? lerp(green, yellow, k.y * k.y) : lerp(yellow, brown, k.y);
    // (under a tree little sun comes through)
    const float shade = p.y > first + 0.3 ? 0.3 : 1;
    const float3 light = sky.rgb * 1.25 + sun.rgb * shade * (0.55 + 0.75 * abs(cos(nod))) + 0.02 + flash.y * 0.4 + lamp_light(p) * 0.9;
    return capsule(v, a, b, radius, 0.6 + 0.8 * blur, w, float4(cover * min(own * light, 1), cover), straw ? 2 : 3);
}
// How much of a pixel a capsule covers, and whether scenery stands before it (soft over a sixth of a unit).
float4 fall_ps(Drawn i) : SV_Target {
    const float over = max(abs(i.uv.y) - i.shape.y, 0);
    const float d = length(float2(i.uv.x, over));
    const float radius = i.shape.x, soft = i.shape.w;
    float a = 1 - smoothstep(max(radius - soft, 0), radius + soft, d);
    // (a leaf: widest a little below its middle, drawn out to a point at its tip and to its stem at the other end, folded
    // along its rib: one half turned from the light)
    float3 tint = 1;
    if (i.kind > 2.5) {
        const float t = clamp(i.uv.y / (i.shape.y + radius), -1, 1), wide = radius * (1 - t * t) * (1 - 0.35 * t);
        const float leaf = 1 - smoothstep(max(wide - soft, 0), wide + soft, abs(i.uv.x));
        const float seen = saturate((radius - 1.2) / 1.5);   // (a small one stays the plain fleck)
        a = lerp(a, leaf * saturate((1 - abs(t)) * 6 + 0.2), seen);
        const float rib = 1 - smoothstep(0, max(0.12 * radius, 0.8), abs(i.uv.x));
        tint = lerp(1, (i.uv.x > 0 ? 0.78 : 1.06) + 0.16 * rib, seen);
    }
    // (a drop's streak: thin at its upper end, whole near its head)
    if (i.kind < 0.5) a *= smoothstep(-1.05, 0.2, -i.uv.y / max(i.shape.y + radius, 1)) * 0.85 + 0.15;
    a *= saturate((scene_w(i.at.xy) - i.shape.z) * 6 + 0.5);
    if (a < 0.002) discard;
    return float4(i.colour.rgb * tint, i.colour.a) * a;
}

// Where drops land: every number a new place each time round, on the rain map's own height there, or the water over it.
struct Splash {
    float4 at : SV_Position;
    noperspective float2 uv : TEXCOORD0;
    nointerpolation float4 light : TEXCOORD1;   // the light it shows, w: how strong
    nointerpolation float4 shape : TEXCOORD2;   // x: 0 a ring on the ground, 1 spray, 2 a ring on water; y: how far along its life; z: pixels across; w: its number's hash
    float depth_w : TEXCOORD3;
};
Splash splash_vs(uint v : SV_VertexID, uint i : SV_InstanceID) {
    Splash o = (Splash)0;
    o.at = float4(-2, -2, -2, 1);
    const uint lives = splash_lives(unit(mix(i + 517u)));
    const float time = ahead.w * (lives / kClockWrap) + unit(mix(i + 91u));
    const uint again = uint(time) % lives;   // (the hour's last life goes on as its first)
    const float f = frac(time);
    const float4 h = four(i * 131u + again, 41u);
    const float box = 22;
    const float2 middle = eye.xz + ahead.xz * 8;
    const float2 off = (frac((h.xy * 256 - middle) / box) - 0.5) * box;
    float3 p = float3(middle.x + off.x, 0, middle.y + off.y);
    float first, solid;
    if (!cell_at(p.xz, first, solid)) return o;
    float y = first < 1e29 ? first : 1e30;
    bool water = false;
    [loop] for (uint k = 0; k < counts.x; ++k) {
        const float4 b = water_box[k];
        const float level = water_height[k / 4][k & 3];
        if (p.x >= b.x && p.z >= b.y && p.x <= b.z && p.z <= b.w && level < y + 0.02) { y = level; water = true; }
    }
    if (y > 1e29 || abs(y - eye.y) > 25) return o;
    p.y = y - 0.015;
    // On water small rings, spread at once and gone; on ground a smaller one on every other, and spray.
    const bool ring = water || (i & 1);
    const float grow = 1 - (1 - f) * (1 - f);
    const float size = ring ? (water ? 0.03 + 0.13 * grow : 0.025 + 0.075 * grow) * (0.55 + 0.9 * h.w * h.w) : 0.05 + 0.05 * h.w;
    const float4 mid = mul(float4(p, 1), to_clip);
    if (mid.w < 0.4) return o;
    const float across = 2 * size * eye.w / mid.w;   // (pixels: too small ones fade out, none drawn under a pixel)
    const float reach = max(abs(off.x), abs(off.y)) / (0.5 * box);
    const float strength = saturate((across - 1.2) * 0.35) * saturate((1 - reach) * 5) * (1 - f) * (ring ? 1 - 0.5 * f : 1) * smoothstep(0.5, 1.5, mid.w);
    if (strength < 0.01) return o;
    const float2 spot = pixel(mid);
    if (spot.x < -across || spot.x > screen.x + across || spot.y < -across || spot.y > screen.y + across) return o;
    if (h.z > gusts(p.xz) * rain.x * 1.3 + 0.15) return o;
    // (local zonecull wx29: not on the top of a roof seen from under it: a hut's roof is thinner than what splash_ps lets by, and
    // its splashes showed on the inside. Seen from below, the way to the eye runs under the same roof beside the splash)
    const float2 toward = eye.xz - p.xz;
    [unroll] for (uint n = 1; n <= 2; ++n) {
        const float3 q = p + (eye.xyz - p) * min(0.7 * n / max(length(toward), 1e-3), 1);
        float over, under;
        if (cell_at(q.xz, over, under) && q.y > over + 0.1) return o;
    }
    const float2 c = corner(v);
    float3 q = p;
    if (ring) q.xz += c * size;
    else {   // (upright, facing the eye)
        const float2 to = normalize(eye.xz - p.xz + 1e-4);
        q.xz += float2(-to.y, to.x) * c.x * size;
        q.y -= (c.y * 0.5 + 0.5) * 2 * size;
    }
    const float4 clip = mul(float4(q, 1), to_clip);
    if (clip.w < 0.4) return o;
    o.at = float4(clip.xy, 0.5 * clip.w, clip.w);
    o.uv = c;
    o.light = float4(min(sky.rgb * 1.1 + 0.05 + sun.rgb * 0.15 + flash.y * 0.5 + lamp_light(p) * 0.7, 1), strength);
    o.shape = float4(water ? 2 : ring ? 0 : 1, f, across, h.w);
    o.depth_w = clip.w;
    return o;
}
float4 splash_ps(Splash i) : SV_Target {
    // (within a third of a unit of the scenery's own depth: the map's cells are half a unit wide, so on a slope the ring lies a little off)
    const float gap = scene_w(i.at.xy) - i.depth_w;
    const float shown = saturate((gap + 0.3) * 8) * saturate((1.2 - gap) * 4);
    if (i.shape.x != 1) {
        // A ring is never seen whole: its low, soft crest catches the sky here and there, in two or three short pieces of
        // its round, each ring's elsewhere, and the water beside them is a shade darker. A glint where the drop went in.
        const float r = length(i.uv), soft = max(0.2, 1.5 * 2 / i.shape.z), e = (r - 0.66) / soft;
        const float2 n = i.uv / max(r, 1e-3);
        const float turn = i.shape.w * 40;
        const float piece = 0.5 * sin(3.1 * n.x + 2.3 * n.y + turn) + 0.5 * sin(4.3 * n.y - 3.7 * n.x + 2.7 * turn);
        const float caught = saturate(piece * 1.5 + 0.1), crest = exp(-e * e) * saturate((1 - r) * 5);
        const float glint = i.shape.x > 1 ? exp(-14 * r * r) * saturate(1 - 3 * i.shape.y) : 0;
        const float a = (crest * caught * 0.5 + glint * 0.5) * i.light.w * shown, dark = crest * (1 - caught) * 0.07 * i.light.w * shown;
        if (a + dark < 0.003) discard;
        return float4(i.light.rgb * a, saturate(a * 0.8 + dark));
    }
    // Spray: a few beads thrown up and out, falling back.
    const float t = i.shape.y;
    float a = 0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const float s = (k + 0.5) / 4 * 2 - 1 + 0.35 * (frac(i.shape.w * (7.3 + 11 * k)) - 0.5);
        const float2 at = float2(s * (0.15 + 0.8 * t), -0.95 + (2.6 + 0.8 * frac(i.shape.w * (3.1 + 5 * k))) * t * (1.05 - t) * 1.6);
        const float2 d = i.uv - at;
        const float bead = 0.1 + 1.0 / i.shape.z;
        a += exp(-dot(d, d) / (bead * bead));
    }
    a = min(a, 1) * 0.6 * i.light.w * shown;
    if (a < 0.003) discard;
    return float4(i.light.rgb * a, a * 0.8);
}

float4 screen_vs(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }
// How open a point is to the sky from above, by the rain map (1: nothing over it, some under leaves, 0 under a roof).
float open_at(float3 p) {
    float open = 0;
    const float2 g = p.xz * 2 - 0.5, c = floor(g), f = g - c;
    const float2 off = abs(p.xz - eye.xz);
    const float unknown = picture.w > 0 ? saturate((max(off.x, off.y) - 52) / 10) : 0.35;   // (as rain_open; no map: a third everywhere)
    [unroll] for (uint k = 0; k < 4; ++k) {
        const float2 s = float2(k & 1, k >> 1);
        float first, solid;
        const float here = !cell_at((c + s + 0.5) * 0.5, first, solid) ? unknown
            : max(1 - smoothstep(0.1, 0.35, p.y - first), 0.6 * (1 - smoothstep(0.1, 0.35, p.y - solid)));
        open += here * (s.x > 0 ? f.x : 1 - f.x) * (s.y > 0 ? f.y : 1 - f.y);
    }
    return open;
}
// How much of the way to a point `r` units off lies under the open sky, in units: what the haze, a storm's dust and a flash
// hang in. Asked in 20 places as far as the map is whole (somewhat closer together near the eye, each moved by a share of its
// own step that differs from pixel to pixel, or a roof's edge would draw contours); a little
// gets in under a roof. A place well under what the rain meets first is under a roof, one over it in the open; one
// between the two is what the place before it was. (local zonecull wx30: asked just before the surface until now, so what lay
// close under a cave's ceiling counted as open and a blizzard hung in the cave, seen in Qufim 2026-12-24. wx23: asked on
// the surface itself a slope counted as the roof of its own lower side, in stripes)
float open_length(float3 way, float r, float2 at) {
    const float near = min(r, 52), shift = frac(52.9829189 * frac(dot(floor(at), float2(0.06711056, 0.00583715))));
    float sum = 0, before = 0, open = open_at(eye.xyz);
    [unroll] for (uint i = 0; i < 20; ++i) {
        const float a = (i + 1) / 20.0, to = 0.5 * (a + a * a);
        const float3 p = eye.xyz + way * (near * lerp(before, to, shift));
        float first, solid;
        if (cell_at(p.xz, first, solid)) {
            const float2 under = p.y - float2(first, solid);   // (+y is down)
            const float2 least = saturate((0.1 - under) * 2.5), most = saturate((2.4 - under) / 1.5);
            open = clamp(open, max(least.x, 0.6 * least.y), max(most.x, 0.6 * most.y));
        } else open = picture.w > 0 ? 0 : 0.35;   // (as open_at: this near the map has all but what no ray reached)
        sum += (to - before) * open;
        before = to;
    }
    // (past the map it goes on as it was at the map's end for a while: a long cave's far end)
    return near * lerp(0.08, 1, sum) + (r - near) * max(open, saturate((r - near - 20) / 60));
}
// Far rain and snow. The haze: how much falls between the eye and the point, thicker and thinner in sheets that drift by.
// The streaks: three rings round the eye, each its own grid of falling streaks (columns across, each its own speed), leaning
// as the wind blows across that way, seen only where the scenery is farther than the ring.
float4 veil_ps(float4 at : SV_Position) : SV_Target {
    const float2 ndc = float2(at.x * screen.z * 2 - 1, 1 - at.y * screen.w * 2);
    const float3 ray = ray_z.xyz + ray_x.xyz * ndc.x + ray_y.xyz * ndc.y;
    const float stretch = length(ray);
    const float3 way = ray / stretch;
    const float r = min(scene_w(at.xy) * stretch, 400);
    const bool snowing = snow.x > rain.x;
    const float much = max(rain.x, snow.x);
    const float level = length(way.xz), around = atan2(way.z, way.x);
    const float rise = way.y / max(level, 0.15);
    // (sheets carried by the wind in the world: the rain's long and upright, the snow's in two sizes. local zonecull wx38:
    // asked at four set places along the way, each for its own stretch of it, so what lies farther off is never the clearer.
    // Asked once on the surface itself, a wall stood clear and sharp-edged behind a nearer one lost in the haze)
    const float3 moved = snowing ? snow_at.xyz : rain_at.xyz;
    const float3 from = eye.xyz - moved, a0 = from + way * 4, a1 = from + way * (snowing ? 11 : 13), a2 = from + way * (snowing ? 22 : 26), a3 = from + way * 42;
    float4 sheets;
    [branch] if (snowing) sheets = float4(puff_snow(a0.x, a0.y, a0.z, true), puff_snow(a1.x, a1.y, a1.z, true), puff_snow(a2.x, a2.y, a2.z, false), puff_snow(a3.x, a3.y, a3.z, false));
    else sheets = float4(0.5, sheet_rain(a1.x, a1.y, a1.z), sheet_rain(a2.x, a2.y, a2.z), sheet_rain(a3.x, a3.y, a3.z));
    // (how much the wind blows across this way, for each unit fallen)
    const float2 side = float2(-way.z, way.x) / max(level, 0.15);
    const float lean = dot(snowing ? flake_wind.zw : float2(rain_at.w, snow_at.w), side) / max(snowing ? flake_at.w : rain.y, 0.5);
    // (never the whole way to its colour: 0.94 at most in a blizzard's thickest sheets, some 0.8 in a squall's, so the world stays there)
    const float thick = wind.z * (snowing ? 0.95 : 0.68);
    // (near the horizon the eye looks through all of it; overhead only through what is still to fall)
    // (local zonecull wx30: only what lies under the open sky of it)
    const float out_open = r > 3 ? open_length(way, r, at.xy) : 0;
    const float slab = out_open / (1 + 2.2 * abs(way.y) * out_open / 60);
    const float4 stretches = 1 - exp(-min(max(slab - 3, 0), float4(5, snowing ? 13 : 17, 30, 400)) / (snowing ? lerp(30, 10, wind.z) : lerp(70, 40, wind.z)));
    float cover = thick * dot(stretches - float4(0, stretches.xyz), 0.1 + 1.8 * sheets);
    cover = min(cover, 0.94);
    float3 light = (haze.rgb + (snowing ? 0.05 * (1 - sky.w) : 0)) * cover;   // (a night's blizzard: driven snow is a little lighter than the night fog)
    light += cover * flash.y * float3(0.3, 0.33, 0.4);
    const float steep = saturate((level - 0.35) * 4);   // (looking up or down the rings close in: none there)
    if (steep > 0) {
        const float fall = snowing ? flake_at.w : rain.y;
        const float fallen = snowing ? flake_at.y : moved.y;
        [unroll] for (uint k = 0; k < 3; ++k) {
            const float ring = k == 0 ? 24 : k == 1 ? 40 : 66;
            const float seen = saturate((r - ring) / (0.12 * ring)) * steep;
            if (seen <= 0) continue;
            const float unit_px = eye.w / (ring * level * stretch);   // (pixels a unit covers out there)
            const float wide = (snowing ? 0.55 : 0.42) * ring / 24, tall = streak_tall(snowing, k);
            const float columns = round(TAU * ring / wide);
            const float height = rise * ring;
            // (the wind's lean shears the columns: what falls in them runs down their slant)
            const float u = (around / TAU) * columns - height * lean / wide + (k + 1) * 37.0;
            const float column = floor(u) - columns * floor(floor(u) / columns);   // (the last column round meets the first)
            const float2 own = float2(cell(int(column), 51 + int(k)), cell(int(column), 87 + int(k)));
            const float v = (height - fallen * (snowing ? speed_snow(own.x) : speed_rain(own.x))) / tall + own.y * 31;
            const int row = streak_row(v, streak_rows(snowing, k));
            if (cell(int(column), row * 3 + int(k) * 977) > much * (snowing ? 0.62 : 0.95) * (0.45 + 0.9 * (k == 0 ? sheets.z : sheets.w))) continue;   // (most cells are empty: the rest only for those that are not)
            const float2 own3 = float2(cell(int(column) + 4096, row), cell(int(column), row + 8192));
            const float fu = frac(u), fv = frac(v);
            float shape;
            if (snowing) {
                // (local zonecull wx38: anywhere in its cell that keeps it whole, and a third of the cells empty in the thickest
                // snow: with every cell full and each flake near its middle a blizzard's far flakes stood in rows)
                // (each its own size and strength, drawn out the way it is driven as the near flakes are: equal round dots
                // looked printed on the picture)
                const float2 look = float2(cell(int(column) + 8192, row), cell(int(column), row + 16384));
                const float big = 0.036 * (0.45 + 0.95 * look.x * look.x) * unit_px, size = max(big, 0.8);
                const float reach = min(flake_at.w * snow.z, 0.6 * tall);
                const float2 rim = min(((size + 0.6) / unit_px * float2(1 + abs(lean), 1) + float2(0, 0.5 * reach)) / float2(wide, tall), float2(0.35, 0.45));
                float2 d = (float2(fu, fv) - rim - (1 - 2 * rim) * own3) * float2(wide, tall);
                d.x += d.y * lean;   // (round in the world, not in the sheared grid)
                d *= unit_px;
                const float drawn = reach * length(float2(lean, 1)) * unit_px;
                const float2 along = normalize(float2(lean, 1));
                d -= along * clamp(dot(d, along), -0.5 * drawn, 0.5 * drawn);
                shape = (1 - smoothstep(size * 0.25, size + 0.7, length(d))) * min(big / 0.8, 1) * (0.3 + 0.6 * look.y) * (2 * size / (2 * size + 0.6 * drawn));
            } else {
                const float d = abs(fu - 0.15 - 0.7 * own3.x) * wide * unit_px;
                const float size = max(0.007 * unit_px, 0.6), len = min((0.35 + 0.4 * own3.y) * (1.1 + 0.12 * fall) / 2.25, 0.95);
                shape = (1 - smoothstep(size * 0.4, size + 0.6, d)) * smoothstep(0, 0.35 * len, fv) * smoothstep(len, 0.75 * len, fv) * min(0.007 * unit_px / 0.6 + 0.35, 1) * 0.5;
            }
            if (shape <= 0) continue;
            // (local zonecull wx27: none under a roof. The rings asked only how far the scenery is, so from its door a cave
            // rained all through: Qufim's way into its caverns, seen 2026-12-24. The last ring reaches past the map's edge
            // along an axis: asked just inside it)
            const float out_there = min(ring / max(level, 0.15), 62 / max(max(abs(way.x), abs(way.z)), 1e-3));
            const float a = shape * seen * (k == 2 ? 0.7 : 1) * open_at(eye.xyz + way * out_there + float3(0, 0.6, 0));   // (wx30: from a little lower, or some fell close under a ceiling)
            const float3 c = min((snowing ? max(sky.rgb * 1.15, max(dot(sky.rgb, 0.39), 0.05)) + lerp(0.2, 0.03, sky.w) + sun.rgb * lerp(0.35, 0.15, sky.w) : lerp(dot(sky.rgb, float3(0.2126, 0.7152, 0.0722)), sky.rgb, 0.3) * 1.25 + lerp(0.075, 0.1, sky.w)) + flash.y * float3(0.35, 0.4, 0.5), 1);
            light = light * (1 - a) + c * a;
            cover = cover + a * (1 - cover);
        }
    }
    if (cover < 0.002) discard;
    // (a shade of noise under one step of the picture's 8 bits, or the haze shows as bands over a flat night sky)
    const float grain = (unit(mix(uint(at.x) + uint(at.y) * 8192u)) - 0.5) / 255;
    return float4(light + grain, cover);
}

// How dusty the ground at a pixel is, by what it is made of: sand and soil whole, grass hardly, stone some; what is not
// known (or not our scenery) over half. (material_maps.cpp's roughnesses in 63rds: stone 26, snow 44, plants 50, sand 55, soil 57)
float dusty(float2 at, float w) {
    const uint2 v = surface[uint3(min(uint2(at * picture.z), uint2(picture.xy) - 1), 0)];
    const float rough = ((v.y & 15) | ((v.y >> 12) & 0xF0)) & 63;
    if (!(abs(asfloat(v.x) - w) < 0.1 + 0.05 * w) || rough < 1 || rough > 62) return 0.6;
    return rough < 47 ? lerp(0.5, 0.15, smoothstep(30, 47, rough)) : lerp(0.15, 1, smoothstep(50, 54, rough));
}
// A dust or sand storm: billows of dust carried by the wind through the air, thickest low down, thin under a roof. How much
// of the picture they hide along a way as far as `r` (summed over six steps, each longer than the last); y: how thick the
// billows on it are for their place (0 to 1).
float2 storm_dust(float3 way, float r, float2 at) {
    const float reach = min(r, 170);
    float through = 0, thick = 0, whole = 0;
    [unroll] for (uint k = 0; k < 6; ++k) {
        const float a = k / 6.0, b = (k + 1) / 6.0;
        const float t = reach * 0.5 * (a * a + b * b), wide = reach * (b * b - a * a);
        const float3 p = eye.xyz + way * t;
        const float2 from = p.xz - snow_at.xz;
        float n = noise_deep(from.x / 36, p.y / 18, from.y / 36, 127, 1023);
        if (k < 4) n = 0.6 * n + 0.4 * noise_deep(from.x / 9 + 3, p.y / 6, from.y / 9 + 7, 511, 1023);   // (farther the steps are too long for it)
        const float low = exp(-max(eye.y - p.y - 2, 0) / 26);   // (+y is down)
        const float open = t < 62 ? lerp(lerp(0.12, 1, open_at(p)), 1, saturate((t - 52) / 10)) : 1;
        const float billow = smoothstep(0.32, 0.68, n), here = wide * low * open;
        through += here * (0.3 + 1.6 * billow), thick += here * billow, whole += here;
    }
    // (some of it before even what is near: what is lit through a storm's dust is dimmer)
    const float shelter = open_length(way, min(r, 64), at) / max(min(r, 64), 1e-3);
    const float cover = blown.w * 1.05 * (1 - exp(-through * lerp(0.008, 0.02, blown.w)));
    return float2(min(max(cover, 0) + (1 - cover) * 0.16 * blown.w * shelter * smoothstep(1, 6, r), 0.93), thick / max(whole, 1e-3));
}
// How much of what lies round a point is open ground at its own height (1: all, 0: a roof is over it, or a drop beside it),
// from the 4 x 4 cells round it by a cubic B-spline; a cell farther off may lie higher or lower by the slope it is off.
// (local zonecull wx26: asked of the point's own cell alone the dust ended in 0.5-unit stairs along a roof's edge and on
// slopes, seen 2026-12-24; between 2 x 2 cells a slanting edge still waved)
float ground_open(float3 p) {
    const float2 g = p.xz * 2 - 0.5, c = floor(g), f = g - c, b = 1 - f;
    const float4 x = float4(b.x * b.x * b.x, 4 + f.x * f.x * (3 * f.x - 6), 4 + b.x * b.x * (3 * b.x - 6), f.x * f.x * f.x) / 6;
    const float4 z = float4(b.y * b.y * b.y, 4 + f.y * f.y * (3 * f.y - 6), 4 + b.y * b.y * (3 * b.y - 6), f.y * f.y * f.y) / 6;
    float open = 0;
    [unroll] for (uint k = 0; k < 16; ++k) {
        const float2 s = float2(k & 3, k >> 2) - 1;
        float first, solid;
        if (!cell_at((c + s + 0.5) * 0.5, first, solid) || solid > 1e29) continue;
        const float high = solid - p.y, slack = 0.7 * 0.5 * length(s - f);
        open += x[k & 3] * z[k >> 2] * smoothstep(-0.6 - slack, -0.3 - slack, high) * (1 - smoothstep(0.2 + slack, 0.9 + slack, high));
    }
    return open;
}
// The scenery's point, from the eye, at a pixel of the depth itself.
float3 depth_point(int2 t) {
    t = clamp(t, 0, int2(picture.xy) - 1);
    const float d = depth[t], w = d >= 1 ? 1e6 : min(depth_map.x / (d - depth_map.y), 1e6);
    const float2 ndc = float2((t.x + 0.5) / picture.z * screen.z * 2 - 1, 1 - (t.y + 0.5) / picture.z * screen.w * 2);
    return (ray_z.xyz + ray_x.xyz * ndc.x + ray_y.xyz * ndc.y) * w;
}
// How much the surface at a pixel of the result faces up (0: a wall or a ceiling), from the depth's own pixels beside it, on
// the nearer side of an edge. (By ddx and ddy the ground showed the depth's rows as stripes: it is smaller than the result.)
float facing(float2 at) {   // (below 0: a ceiling)
    const int2 t = int2(at * picture.z);
    const float3 p = depth_point(t);
    const float3 l = p - depth_point(t - int2(1, 0)), r = depth_point(t + int2(1, 0)) - p;
    const float3 u = p - depth_point(t - int2(0, 1)), d = depth_point(t + int2(0, 1)) - p;
    float3 n = cross(dot(l, l) < dot(r, r) ? l : r, dot(u, u) < dot(d, d) ? u : d);
    n *= dot(n, p) > 0 ? -1 : 1;
    return -n.y / max(length(n), 1e-9);
}
float facing_up(float2 at) { return saturate(facing(at)); }
// (local zonecull wx40) Whether dust can lie at a point near the ground's height: never on a ceiling. Mountains here have
// no top of their own: seen from above, a cave's ceiling is the ground, and the dust ran over it (Mount Zhayolm, seen
// 2026-12-24). On what stands steep, a cave's wall or a person's boots, only if a step back toward the eye is not under a
// roof (the mean of four cells): a wall under its own ceiling has none, boots in the open keep theirs. A character's pixel
// (the depth there is not our scenery's) goes by that step alone: its faces that lean down a little were left out one by
// one, so a storm's dust drew their flat outlines on its legs (Eastern Altepa, seen 2026-12-27).
bool dust_scenery(float2 at) {
    const int2 t = clamp(int2(at * picture.z), 0, int2(picture.xy) - 1);
    const float d = depth[t], w = d >= 1 ? 1e6 : min(depth_map.x / (d - depth_map.y), 1e6);
    return abs(asfloat(surface[uint3(t, 0)].x) - w) < 0.001 + 0.0005 * w;
}
float dust_lies(float2 at, float3 p, float3 way, float r) {
    const float up = dust_scenery(at) ? facing(at) : 0;
    float lies = smoothstep(-0.3, -0.05, up);
    [branch] if (lies > 0 && up < 0.4) {
        const float3 q = p - way * min(1.5, 0.5 * r);
        const float2 g = q.xz * 2 - 0.5, c = floor(g), f = g - c;
        float open = 0;
        [unroll] for (uint k = 0; k < 4; ++k) {
            const float2 s = float2(k & 1, k >> 1);
            float first, solid;
            const bool roof = cell_at((c + s + 0.5) * 0.5, first, solid) && solid < 1e29;
            open += (s.x > 0 ? f.x : 1 - f.x) * (s.y > 0 ? f.y : 1 - f.y) * (roof ? smoothstep(-0.9, -0.4, solid - q.y) : 1);
        }
        lies *= lerp(open, 1, smoothstep(0.2, 0.4, up));
    }
    return lies;
}
// (step 3) Dust driven over dry ground: long thin wisps that run with the wind close over it, thickest where a front passes,
// round the feet of what stands there; and a little in the air before what is far.
float4 dust_ps(float4 at : SV_Position) : SV_Target {
    const float2 ndc = float2(at.x * screen.z * 2 - 1, 1 - at.y * screen.w * 2);
    const float3 ray = ray_z.xyz + ray_x.xyz * ndc.x + ray_y.xyz * ndc.y;
    const float w = scene_w(at.xy);
    const float r = w * length(ray);
    if (w > 9e5 && blown.w <= 0) discard;
    const float3 p = eye.xyz + ray * w;
    float cover = w > 9e5 || r <= 15 ? 0 : 0.14 * blown.y * (1 - exp(-max(open_length(ray / length(ray), r, at.xy) - 15, 0) / 90));   // (little under a roof)
    const float near = saturate((58 - r) / 28) * smoothstep(1, 3, r);
    float3 shade = 1;
    [branch] if (near > 0) {
        float low = ground_open(p);
        [branch] if (low > 0.004) low *= dust_lies(at.xy, p, ray / length(ray), r);
        [branch] if (low > 0.004) {
            // (toward a roof's edge only the thickest threads are left: it frays instead of drawing a line)
            // (the grain drawn out along the wind by a mean of places down it: turned axes would swing round the zone's middle)
            const float2 from = p.xz - snow_at.xz, step = downwind() * 0.6;
            float sum = 0;
            [unroll] for (int k = -5; k <= 5; ++k) sum += dust_grain(from.x + step.x * k, from.y + step.y * k);
            const float front = front_at(p.x, p.z, snow_at.x, snow_at.z);
            cover += blown.y * 0.85 * near * low * dusty(at.xy, w) * smoothstep(0.47, 0.66, sum / 11 - 0.16 * (1 - low)) * (0.1 + 0.25 * blown.y + (0.9 - 0.25 * blown.y) * front);
            shade = 1.08 - float3(0.24, 0.3, 0.38) * smoothstep(0.54, 0.7, sum / 11);   // (a thick thread shades itself: over sand as pale as it that is all there is to see)
        }
    }
    float3 light = dust.rgb * shade * cover;
    [branch] if (blown.w > 0) {
        const float3 way = normalize(ray);
        const float2 of = storm_dust(way, r, at.xy);
        const float air = of.x;
        // (warmer than the ground's and never glaring, brighter toward the sun or moon, a thick billow darker than a thin one)
        float3 storm = dust.rgb * float3(1.04, 0.9, 0.73) * (1.1 - 0.32 * of.y);
        storm *= min(1, 0.66 / max(dot(storm, float3(0.2126, 0.7152, 0.0722)), 1e-3));
        storm = min(storm * (1.06 - 0.16 * of.y) + sun.rgb * 0.2 * pow(saturate(dot(way, sun_to.xyz)), 5), 1);
        light = light * (1 - air) + storm * air;
        cover += air * (1 - cover);
    }
    if (cover < 0.003) discard;
    const float grain = (unit(mix(uint(at.x) + uint(at.y) * 8192u)) - 0.5) / 255;
    return float4(light + grain, cover);
}

// A lightning flash over the picture (blended as picture times 1 + this): the sky most, brightest toward the bolt, and
// the ground by how open it is to the sky from above and how much it faces up; under a roof next to none.
float4 flash_ps(float4 at : SV_Position) : SV_Target {
    const float2 ndc = float2(at.x * screen.z * 2 - 1, 1 - at.y * screen.w * 2);
    const float3 ray = ray_z.xyz + ray_x.xyz * ndc.x + ray_y.xyz * ndc.y;
    const float w = scene_w(at.xy);
    const float3 tint = float3(0.95, 1, 0.75);   // (near white: the night's own picture is violet or blue, and a bluer light made a beach glow violet)
    if (w > 9e5) {
        const float3 way = normalize(ray);
        const float to = saturate(dot(normalize(way.xz + 1e-5), flash.zw));
        return float4(tint * flash.x * (0.55 + 0.45 * to * to * to), 0);
    }
    const float3 p = eye.xyz + ray * w;
    const float open = open_at(p);
    return float4(tint * flash.x * open * lerp(0.4, 0.95, facing_up(at.xy)), 0);
}
// What a flash adds where the picture is near black (blended as a screen: the picture's own white is never passed): the
// clouds, and the air before far scenery. By night the picture alone, however much it is multiplied, stays black.
float4 glow_ps(float4 at : SV_Position) : SV_Target {
    const float2 ndc = float2(at.x * screen.z * 2 - 1, 1 - at.y * screen.w * 2);
    const float3 ray = ray_z.xyz + ray_x.xyz * ndc.x + ray_y.xyz * ndc.y, way = normalize(ray);
    const float w = scene_w(at.xy);
    const float to = saturate(dot(normalize(way.xz + 1e-5), flash.zw)), side = to * to * to * to;
    // (cloud: brighter and darker in patches, most of it round the bolt and low over the horizon)
    const float2 up = way.xz / max(-way.y + 0.25, 0.1);
    const float patches = 0.55 + 0.9 * noise(up * 1.7 + flash.zw * 9) * noise(up * 4.1 + 3);
    const float cloud = (0.35 + 0.65 * side) * patches * lerp(1, 0.6, saturate(-way.y));
    // (wx28: under a roof none of the clouds' light hangs in the air)
    const float air = w > 9e5 ? 1 : w <= 12 ? 0 : 0.55 * (1 - exp(-max(open_length(way, w * length(ray), at.xy) / length(ray) - 12, 0) / 110));
    float lit = cloud * air;
    if (w < 60) {   // (wet ground in the open shows some of it)
        const float3 p = eye.xyz + ray * w;
        lit += 0.3 * facing_up(at.xy) * open_at(p) * (1 - w / 60);
    }
    return float4(float3(0.7, 0.78, 0.92) * bolt.z * lit, 0);
}

// The bolt's pieces: a white core one to three pixels wide in a violet glow, behind the scenery nearer than it.
struct Bolt { float4 at : SV_Position; noperspective float2 uv : TEXCOORD0; nointerpolation float4 shape : TEXCOORD1; };
Bolt bolt_vs(uint v : SV_VertexID, uint i : SV_InstanceID) {
    Bolt o = (Bolt)0;
    o.at = float4(-2, -2, -2, 1);
    const Piece s = bolt_pieces[i];
    const float4 c0 = mul(float4(eye.xyz + s.a, 1), to_clip), c1 = mul(float4(eye.xyz + s.b, 1), to_clip);
    if (c0.w < 1 || c1.w < 1) return o;
    const float2 a = pixel(c0), b = pixel(c1), way = b - a;
    const float len = max(length(way), 1e-3), glow = 11 * s.width + 3;
    const float2 along = way / len, across = float2(-along.y, along.x), c = corner(v);
    const float2 size = float2(glow, 0.5 * len + glow), px = 0.5 * (a + b) + across * c.x * size.x + along * c.y * size.y;
    o.at = float4(px.x * screen.z * 2 - 1, 1 - px.y * screen.w * 2, 0.5, 1);
    o.uv = c * size;
    o.shape = float4(0.5 * len, s.width, s.light, min(c0.w, c1.w));
    return o;
}
float4 bolt_ps(Bolt i) : SV_Target {
    if (scene_w(i.at.xy) < i.shape.w) discard;
    const float d = length(float2(i.uv.x, max(abs(i.uv.y) - i.shape.x, 0)));
    const float core = 1 - smoothstep(0.35 * i.shape.y, 0.35 * i.shape.y + 1.1, d), glow = exp(-d / (2.6 * i.shape.y + 0.8)) * 0.42;
    const float3 c = (core * float3(0.95, 0.96, 1) + glow * float3(0.55, 0.55, 0.95)) * i.shape.z * bolt.x;
    return float4(c, 0);   // (the brighter of it and the picture is kept: pieces meet without beads)
}
