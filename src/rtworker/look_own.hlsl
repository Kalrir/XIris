// Path tracing's own grain remover, second design (look_role.cpp's own_pass), before DLSS, by the player's choice (own_remover).
// look_clean.hlsl stays for AMD's way and ray tracing's reflections. The picture comes in parts (look_bounce.hlsl's
// `in_parts`): what has no grain, and three lights that have. Only those are smoothed, and nothing is ever divided by a
// colour it was not multiplied with (the sun's share cut at white, so divided, showed white ground's texture upside down):
//   picture = base + 2 * albedo * matte light + visibility * the sun's share + mirror share * mirror light
//
// `gather`: this frame's three lights added to their histories, found where the pixel stood last frame, on the same
//   surface; with each the grain still in it. The visibility is bound by this frame's rays around (a moving shadow leaves
//   no trail); the matte light follows lamps and spells by a gain on its whole history.
// `smooth`: one step of the smoothing, the three lights at once: 3 x 3 pixels, 1, 2, 5 and 11 apart, by surface and by how
//   far the grain of both pixels explains their difference. No step goes back into the history.
// `finish`: the last step, and the picture put together, the game's effects laid over it.
// Each once more with the mirror light (`..._mirrors`), for frames where something can mirror.
Texture2D<float4> light_in : register(t0), full : register(t1), albedo : register(t2), base : register(t3), normal : register(t4);
Texture2D<float> depth : register(t5), reach : register(t9);
Texture2D<float2> motion : register(t6);
Texture2D<float4> view_colour : register(t7), view_before : register(t8);
RWTexture2D<float4> history[2] : register(u0), gleam[2] : register(u2), traces[2] : register(u4), mirror : register(u13), picture : register(u14);
RWTexture2D<uint> surface[2] : register(u6);
RWTexture2D<uint2> lights[2] : register(u8), gleams[2] : register(u10);
RWTexture2D<float2> slopes : register(u12);
struct Job {            // 32 root constants
    float4 size;        // width, height, 1/width, 1/height
    float4 lens;        // P._43, P._34*P._33, the camera shift (pixels, x right, y down)
    float4 before[3];   // last frame's clip x, y, w of a still point, from (x * w, y * w, w, 1) now
    float4 ray;         // the look's way at view distance 1: x * ray.x + ray.z, y * ray.y + ray.w
    float4 tune;        // least share of a new frame, the mirror light's, a sample's cap (times the light round it); w not used
    uint4 step;         // x: this frame's history; y: 1 start afresh; z: spacing; w: bit 0 which lights are read, bit 1 effects laid over
};
ConstantBuffer<Job> job : register(b0);
#include "look_common.hlsli"
float bright(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 capped(float3 c, float most) {   // (a sample that is no number is left black: in the history it would stay for good)
    const float b = bright(c);
    return (asuint(b) & 0x7F800000) == 0x7F800000 ? 0 : b > most ? c * (most / b) : c;
}
float falloff(float x) { x = saturate(1 - x / 3); return x * x; }   // (about exp(-x), nothing past 3)
float pow64(float x) { x *= x; x *= x; x *= x; x *= x; x *= x; return x * x; }
bool inside(int2 q) { return all(q >= 0) && all(q < int2(job.size.xy)); }
float corner(float2 t, uint k) { return ((k & 1) ? t.x : 1 - t.x) * ((k >> 1) ? t.y : 1 - t.y); }
float3 last_place(float2 ndc, float w) {
    const float4 c = float4(ndc * w, w, 1);
    return float3(dot(job.before[0], c), dot(job.before[1], c), dot(job.before[2], c));
}
uint pack_rgb(float3 c) {   // nine bits each and one exponent
    c = clamp(c, 0, 60000);
    const float e = max(floor(log2(max(max(c.r, c.g), max(c.b, 1.6e-5)))) + 1, -15);
    const uint3 q = min(uint3(c * exp2(9 - e) + 0.5), 511);
    return q.r | q.g << 9 | q.b << 18 | uint(e + 15) << 27;
}
float3 unpack_rgb(uint v) { return float3(v & 511, (v >> 9) & 511, (v >> 18) & 511) * exp2(float(v >> 27) - 24); }
uint pack_surface(float3 n, float iw, bool character) {   // 1 / view distance (half float, bit 15 a character), normal 8 + 8
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    const float2 o = n.z >= 0 ? n.xy : (1 - abs(n.yx)) * float2(n.x < 0 ? -1 : 1, n.y < 0 ? -1 : 1);
    const uint2 k = uint2(saturate(o * 0.5 + 0.5) * 255 + 0.5);
    return max(f32tof16(iw), 1u) | (character ? 0x8000u : 0u) | k.x << 16 | k.y << 24;
}
float surface_iw(uint s) { return f16tof32(s & 0x7fff); }
float3 surface_normal(uint s) {
    const float2 o = float2((s >> 16) & 255, s >> 24) / 127.5 - 1;
    float3 n = float3(o, 1 - abs(o.x) - abs(o.y));
    const float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}
struct Lit { float3 light; float sun, grain, sun_grain; };   // grain: the deviation still in it (under 0: no such light here yet)
uint pack_grain(float g, float top) { return g < 0 ? 1023u : min(uint(sqrt(g / top) * 1000 + 0.5), 1000u); }
float unpack_grain(uint q, float top) { return q == 1023 ? -1 : q * 1e-3 * (q * 1e-3) * top; }
uint2 pack(Lit c) { return uint2(pack_rgb(c.light), uint(saturate(c.sun) * 4095 + 0.5) | pack_grain(c.grain, 8) << 12 | pack_grain(c.sun_grain, 0.5) << 22); }
Lit unpack(uint2 v) { const Lit c = {unpack_rgb(v.x), (v.y & 4095) / 4095.0, unpack_grain((v.y >> 12) & 1023, 8), unpack_grain(v.y >> 22, 0.5)}; return c; }
// The deviation of a mean of so many frames: from its own brightness squared, at first from this frame's pixels around it.
float grain_of(float3 light, float square, float round, float frames, float least) {
    const float n = clamp(frames, 1, (2 - least) / least), k = saturate(4 / n), b = bright(light);
    return sqrt(lerp(max(square - b * b, 0), round * round, k * k) / n);
}
bool same(int2 q, uint s, float3 n, float iw, float loose) {   // last frame's pixel q showed this surface
    const uint t = inside(q) ? surface[(job.step.x & 1) ^ 1][q] : 0;
    return t != 0 && ((t ^ s) & 0x8000) == 0 && abs(surface_iw(t) - iw) < loose && dot(surface_normal(t), n) > 0.7;
}
struct Past { float3 light; float frames, square, fast, slow, total, sun, sun_total; };
void take(int2 q, float w, inout Past p) {
    const uint was = (job.step.x & 1) ^ 1;
    const float4 h = history[was][q], t = traces[was][q];
    const float f = fmod(h.a, 64);
    if (f > 0) p.light += w * h.rgb, p.frames += w * f, p.square += w * t.y, p.fast += w * t.z, p.slow += w * t.w, p.total += w;
    if (t.x >= 0) p.sun += w * t.x, p.sun_total += w;
}
// This frame around each pixel: matte brightness, the sun's ray, mirror brightness (each -1: no sample), 1 / view distance (0: not ours).
groupshared float4 around[12 * 12];
groupshared float near_by[12 * 12];   // 1 / the mirror ray's length
void gather_at(uint3 id, uint3 group, uint3 in_group, uint index, const bool mirrors) {
    for (uint a = index; a < 144; a += 64) {
        const int2 q = int2(group.xy) * 8 - 2 + int2(a % 12, a / 12);
        const float3 nq = inside(q) ? normal[q].xyz : 0;
        float4 v = float4(-1, -1, -1, 0);
        if (dot(nq, nq) > 0.25) {
            const float4 l = light_in[q];
            v = float4(l.a < 2 ? min(bright(l.rgb), 16) : -1, l.a < 2 ? l.a : l.a - 4, -1, (depth[q] - job.lens.y) / job.lens.x);
            const float4 m = mirrors ? mirror[q] : 0;
            if (mirrors && m.a > 0 && m.r >= 0) v.z = min(bright(m.rgb), 16), near_by[a] = 1 / max(reach[q], 0.01);
        }
        around[a] = v;
    }
    GroupMemoryBarrierWithGroupSync();
    const int2 px = int2(id.xy);
    if (!inside(px)) return;
    const uint now = job.step.x & 1, was = now ^ 1;
    const int at = int((in_group.y + 2) * 12 + in_group.x + 2);
    const float4 me = around[at];
    const float iw = me.w, least = job.tune.x;
    if (iw <= 0) { surface[now][px] = 0; return; }   // (whoever reads the others asks this one first)
    const float4 n4 = normal[px];
    const float3 n = normalize(n4.xyz);
    const uint s = pack_surface(n, iw, n4.a < 0);
    // The surface's slope: the gentler side each way, so an edge beside the pixel does not count.
    const float2 d0 = iw - float2(around[at - 1].w, around[at - 12].w), d1 = float2(around[at + 1].w, around[at + 12].w) - iw;
    const float2 slope = clamp(float2(abs(d0.x) < abs(d1.x) ? d0.x : d1.x, abs(d0.y) < abs(d1.y) ? d0.y : d1.y), -0.1 * iw, 0.1 * iw);
    surface[now][px] = s, slopes[px] = slope;
    float3 mean = 0, square = 0, count = 0;
    float near = 0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            const int k = at + y * 12 + x;
            const float4 a = around[k];
            const float go = dot(slope, float2(x, y)), off = abs(a.w - iw - go);
            if (off > 0.1 * iw) continue;   // (the sun's ray: anything near; among leaves hardly two pixels share a surface)
            float3 there = step(0, a.xyz);
            if (off > 0.02 * iw + 0.5 * abs(go)) there.xz = 0;
            mean += there * a.xyz, square += there * a.xyz * a.xyz, count += there;
            if (mirrors && there.z > 0) near += near_by[k];
        }
    const float3 others = (mean - max(me.xyz, 0)) / max(count - 1, 1);   // (without the pixel itself)
    mean /= max(count, 1);
    const float3 spread = sqrt(max(square / max(count, 1) - mean * mean, 0));
    // Last frame's place, and the pixels there that showed this surface.
    const float2 seen_at = float2(px) - job.lens.zw, ndc = float2(2 * seen_at.x * job.size.z - 1, 1 - 2 * seen_at.y * job.size.w);
    const float2 from = float2(px) + motion[px];
    Past p = (Past)0;
    if (!job.step.y) {
        const float then = last_place(ndc, 1 / iw).z, iw_then = then > 0 ? 1 / then : iw;
        const float loose = abs(slope.x) + abs(slope.y) + (n4.a < 0 ? 0.06 : 0.03) * iw;
        const int2 b = int2(floor(from));
        for (uint k = 0; k < 4; ++k) {
            const float w = corner(from - b, k);
            const int2 q = b + int2(k & 1, k >> 1);
            if (w > 0.01 && same(q, s, n, iw_then, loose)) take(q, w, p);
        }
        // None (the camera's shift showed something else here last frame): the first pixel around that did, as 8 frames at most.
        static const int2 ring[8] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1), int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1)};
        [branch] if (p.total + p.sun_total <= 0)
            [loop] for (uint r = 0; r < 8; ++r) {
                const int2 q = int2(floor(from + 0.5)) + ring[r];
                if (same(q, s, n, iw_then, loose)) { take(q, 1, p); p.frames = min(p.frames, 8); break; }
            }
    }
    float frames = 0, m2 = 0, fast = mean.x, slow = mean.x;
    Lit c = (Lit)0;
    if (p.total > 0) {
        c.light = p.light / p.total, frames = p.frames / p.total, m2 = p.square / p.total, fast = p.fast / p.total, slow = p.slow / p.total;
        if (count.x >= 3) fast = lerp(fast, mean.x, max(1 / (frames + 1), 0.3)), slow = lerp(slow, mean.x, max(1 / (frames + 1), least));
        // A flickering lamp, a spell: the last few frames' light around against the longer mean. Past what grain explains, the
        // whole history goes up or down with it, its detail kept.
        const float b0 = bright(c.light), one = sqrt(max(m2 - b0 * b0, 0));
        const float sure = 0.26 * max(spread.x, one) / sqrt(max(count.x, 1)) + 0.01 * slow + 1e-4;
        const float gain = clamp(lerp(1, fast / max(slow, 1e-4), smoothstep(2, 4, abs(fast - slow) / sure)), 0.1, 10);
        slow *= gain;
        // ... and a change smaller than the square around it (a lamp shadow's edge): held near what those frames showed.
        const float b1 = b0 * gain, wide = spread.x + 0.5 * fast, b2 = count.x >= 5 ? clamp(b1, fast - wide, fast + wide) : b1;
        c.light = b0 > 1e-4 ? c.light * (b2 / b0) : b2.xxx;
        m2 = max(m2 * gain * gain + b2 * b2 - b1 * b1, 0);
    }
    // The visibility: this frame's rays around bound it (in whole light or shadow they all agree: no trail). Its grain is known
    // from itself: a yes or no of chance v.
    c.sun_grain = -1;
    if (me.y >= 0) {
        const bool had = p.sun_total > 0 && frames >= 1;
        const float age = had ? min(frames + 1, 31) : 1, many = clamp(age, 1, (2 - least) / least);
        c.sun = had ? p.sun / p.sun_total : mean.y;
        if (had && count.y >= 5) c.sun = clamp(c.sun, mean.y - 2 * spread.y, mean.y + 2 * spread.y);
        if (had) c.sun = lerp(c.sun, me.y, max(1 / age, least));
        const float v = (many * c.sun + 4 * mean.y) / (many + 4);
        c.sun_grain = sqrt(v * (1 - v) / many);
    }
    if (me.x >= 0) {
        const float3 x = capped(light_in[px].rgb, job.tune.z * max(others.x, bright(c.light)) + 0.05);
        frames = min(floor(frames + 0.05) + 1, 31);
        const float share = max(1 / frames, least), b = bright(x);
        c.light = lerp(c.light, x, share), m2 = lerp(m2, b * b, share);
    }
    c.grain = frames > 0 ? grain_of(c.light, m2, spread.x, frames, least) : -1;
    float g_frames = 0;
    if (mirrors) {
        const float4 m = mirror[px];
        float4 g = 0;        // the mirror light and its brightness squared
        float grain = -2;    // (no mirror here)
        [branch] if (m.a > 0) {
            // What a mirror shows moves as if it stood as far behind it as the ray went; a rough one's or a body's: with the surface.
            const float w = 1 / iw, eye = w * length(float3(ndc * job.ray.xy + job.ray.zw, 1));
            const float3 l = last_place(ndc, w * (1 + count.z / max(near, 1e-5) / eye));
            const float2 behind = float2(l.x / l.z + 1, 1 - l.y / l.z) * 0.5 * job.size.xy + job.lens.zw;
            const float2 place = n4.a < 0 || l.z <= 0 || count.z < 1 ? from : lerp(behind, from, smoothstep(0.25, 0.6, n4.a));
            const int2 b = int2(floor(place));
            float total = 0;
            for (uint k = 0; k < 4 && !job.step.y; ++k) {
                const float part = corner(place - b, k);
                const int2 q = b + int2(k & 1, k >> 1);
                if (part < 0.01 || !inside(q)) continue;
                const uint t = surface[was][q];
                const float f = floor(history[was][q].a / 64);
                if (t == 0 || f < 1 || ((t ^ s) & 0x8000) != 0 || dot(surface_normal(t), n) < 0.9) continue;
                g += part * gleam[was][q], g_frames += part * f, total += part;
            }
            if (total > 0) g /= total, g_frames /= total;
            if (total > 0 && count.z >= 5) {
                const float b0 = bright(g.rgb), wide = 2 * spread.z + 0.1 * mean.z, b1 = clamp(b0, mean.z - wide, mean.z + wide);
                g = float4(b0 > 1e-4 ? g.rgb * (b1 / b0) : b1.xxx, max(g.a + b1 * b1 - b0 * b0, 0));
            }
            if (me.z >= 0) {
                const float3 x = capped(m.rgb, job.tune.z * max(others.z, bright(g.rgb)) + 0.05);
                g_frames = min(floor(g_frames + 0.05) + 1, 31);
                g = lerp(g, float4(x, bright(x) * bright(x)), max(1 / g_frames, job.tune.y));
            }
            grain = g_frames > 0 ? grain_of(g.rgb, g.a, spread.z, g_frames, job.tune.y) : -1;
        }
        gleam[now][px] = g;
        gleams[0][px] = uint2(pack_rgb(g.rgb), asuint(grain));
    }
    history[now][px] = float4(c.light, floor(frames + 0.05) + 64 * floor(g_frames + 0.05));
    traces[now][px] = float4(me.y >= 0 ? c.sun : -1, m2, fast, slow);
    lights[0][px] = pack(c);
}
// One step of the smoothing: 3 x 3 pixels, job.step.z apart (1, 2, 5, 11). Two pixels' lights are alike as far as the grain of
// BOTH explains their difference (by the pixel's own alone, bright grains were left out by their steadier neighbours).
Lit smoothed(int2 px, uint s, const bool mirrors, out float4 g) {
    const uint now = job.step.x & 1, from = job.step.w & 1;
    const float3 n = surface_normal(s);
    const float iw = surface_iw(s);
    const float2 slope = slopes[px];
    Lit c = unpack(lights[from][px]);
    const uint2 mine = mirrors ? gleams[from][px] : uint2(0, asuint(-2.0f));
    g = float4(unpack_rgb(mine.x), asfloat(mine.y));
    const float cb = bright(c.light), gb = bright(g.rgb);
    float3 light = 0, seen = 0, total = 0, grain = 0;   // (total, grain: matte, sun, mirror)
    float sun = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            const int2 q = px + int2(x, y) * int(job.step.z);
            if (!inside(q)) continue;
            const uint sq = surface[now][q];
            if (sq == 0 || ((sq ^ s) & 0x8000) != 0) continue;
            const float go = dot(slope, float2(x, y) * float(job.step.z));
            const float w = (x == 0 ? 0.4f : 0.3f) * (y == 0 ? 0.4f : 0.3f) * falloff(abs(surface_iw(sq) - iw - go) / (0.5 * abs(go) + 0.01 * iw));
            if (w < 1e-3) continue;
            const float wn = w * pow64(saturate(dot(surface_normal(sq), n)));
            const Lit t = unpack(lights[from][q]);
            if (t.grain >= 0) {
                const float k = c.grain < 0 ? wn : wn * falloff(abs(bright(t.light) - cb) / (2.12 * length(float2(c.grain, t.grain)) + 1e-3));
                light += k * t.light, grain.x += k * k * t.grain * t.grain, total.x += k;
            }
            if (t.sun_grain >= 0) {   // (whichever way the surface is bent: the light's way to it is the same)
                const float k = c.sun_grain < 0 ? w : w * falloff(abs(t.sun - c.sun) / (1.77 * length(float2(c.sun_grain, t.sun_grain)) + 0.01));
                sun += k * t.sun, grain.y += k * k * t.sun_grain * t.sun_grain, total.y += k;
            }
            if (mirrors && g.a > -1.5) {
                const uint2 v = gleams[from][q];
                const float3 l = unpack_rgb(v.x);
                const float gq = asfloat(v.y), k = g.a < 0 ? wn : wn * falloff(abs(bright(l) - gb) / (2.12 * length(float2(g.a, gq)) + 1e-3));
                if (gq >= 0) seen += k * l, grain.z += k * k * gq * gq, total.z += k;
            }
        }
    if (total.x > 1e-5) c.light = light / total.x, c.grain = sqrt(grain.x) / total.x;
    if (total.y > 1e-5) c.sun = sun / total.y, c.sun_grain = sqrt(grain.y) / total.y;
    if (total.z > 1e-5) g = float4(seen / total.z, sqrt(grain.z) / total.z);
    return c;
}
void smooth_at(int2 px, const bool mirrors) {
    const uint s = inside(px) ? surface[job.step.x & 1][px] : 0, into = (job.step.w & 1) ^ 1;
    float4 g;
    if (s != 0) lights[into][px] = pack(smoothed(px, s, mirrors, g));
    if (s != 0 && mirrors) gleams[into][px] = uint2(pack_rgb(g.rgb), asuint(g.a));
}
void finish_at(int2 px, const bool mirrors) {   // the last step, and the picture put together
    if (!inside(px)) return;
    const uint s = surface[job.step.x & 1][px];
    float3 c = full[px].rgb;   // (a pixel not ours: its picture, effects and all)
    if (s != 0) {
        float4 g;
        const Lit l = smoothed(px, s, mirrors, g);
        const float4 a = albedo[px], sun = full[px];   // (sun.a: white here, under the fog; the light and the sun together go no further)
        const float3 matte = 2 * a.rgb * l.light;
        const float share = mirrors ? mirror[px].a : 0;
        c = base[px].rgb + matte + min((l.sun_grain < 0 ? 0 : l.sun) * sun.rgb, max(sun.a - matte, 0)) + share * g.rgb;
        if (a.a < 0.25) c = lerp(view_colour[px].rgb, g.rgb, share);   // (the game's own sea)
        else if (job.step.w & 2)
            c = a.a < 0.75 ? effects_under(c, float4(g.rgb, share), view_colour, view_before, px) : effects(c, view_colour, view_before, px);
    }
    picture[px] = float4(max(c, 0), 1);
}
#define GROUP uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 in_group : SV_GroupThreadID, uint index : SV_GroupIndex
[numthreads(8, 8, 1)] void gather(GROUP) { gather_at(id, group, in_group, index, false); }
[numthreads(8, 8, 1)] void gather_mirrors(GROUP) { gather_at(id, group, in_group, index, true); }
[numthreads(8, 8, 1)] void smooth(uint3 id : SV_DispatchThreadID) { smooth_at(int2(id.xy), false); }
[numthreads(8, 8, 1)] void smooth_mirrors(uint3 id : SV_DispatchThreadID) { smooth_at(int2(id.xy), true); }
[numthreads(8, 8, 1)] void finish(uint3 id : SV_DispatchThreadID) { finish_at(int2(id.xy), false); }
[numthreads(8, 8, 1)] void finish_mirrors(uint3 id : SV_DispatchThreadID) { finish_at(int2(id.xy), true); }
