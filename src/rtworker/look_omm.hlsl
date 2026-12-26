// (local zonecull wx16) A cut-out shape's opacity micromap, made once with the shape: each of its triangles cut in 4^level
// small ones (the order the ray tracing hardware reads them in), each marked open, solid, or "ask the texture". The card
// then answers a ray through leaves by itself nearly everywhere, and only the leaves' edges come back to the shaders'
// cut-out test (look_sun.hlsl's casts, look_bounce.hlsl's cut_out: the same rule as here).
// Two answers in one: a small triangle is settled (open or solid) only where the texture's three finest levels all agree with
// its level at a quarter of a unit, the one the light meters and the bounces read; everywhere else the mark says "ask", and
// which way the quarter-unit level goes, which those rays take as it is (RAY_FLAG_FORCE_OMM_2_STATE).
ByteAddressBuffer shapes[] : register(t0, space1);
Texture2D<float4> images[] : register(t0, space2);
SamplerState wrap : register(s0);
RWByteAddressBuffer states : register(u0);    // two bits a small triangle, 4^level of them a triangle
RWByteAddressBuffer indices : register(u1);   // a triangle's micromap: its own, or one of the four that are all one mark
cbuffer job : register(b0) {
    uint first, part;       // the shape's first view, the part
    uint base, start;       // the part's first triangle among the shape's, the first triangle of this dispatch
    uint level;             // 2 to 5
};
static const float kRule = 96.5 / 255;   // round(saturate(4 x vertex alpha x texel alpha) x 255) above 96
static const uint kFinest = 3;           // texture levels that must agree
static const int kMostTexels = 14;       // a small triangle more texels than this across: asked

uint even_bits(uint x) {
    x &= 0x55555555;
    x = (x | (x >> 1)) & 0x33333333;
    x = (x | (x >> 2)) & 0x0F0F0F0F;
    x = (x | (x >> 4)) & 0x00FF00FF;
    return (x | (x >> 8)) & 0x0000FFFF;
}
uint folded(uint x) {
    x ^= x >> 1;
    x ^= x >> 2;
    x ^= x >> 4;
    return x ^ (x >> 8);
}
// Small triangle `index`'s three corners (barycentrics of the triangle's second and third corner).
void corners(uint index, out float2 c[3]) {
    const uint b0 = even_bits(index), b1 = even_bits(index >> 1);
    const uint fx = folded(b0), fy = folded(b0 & ~b1), t = fy ^ b1, most = (1u << level) - 1;
    uint u = ((fx & ~t) | (b0 & ~t) | (~b0 & ~fx & t)) & most;
    uint v = (fy ^ b0) & most;
    const uint w = ((~fx & ~t) | (b0 & ~t) | (~b0 & fx & t)) & most;
    float step = 1.0 / (1u << level);
    const bool upright = ((u ^ v ^ w) & 1) != 0;
    if (!upright) ++u, ++v;
    const float2 at = float2(u, v) * step;
    if (!upright) step = -step;
    c[0] = at;
    c[1] = at + float2(step, 0);
    c[2] = at + float2(0, step);
}
groupshared uint all_or, all_and;

[numthreads(16, 1, 1)]
void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    if (thread == 0) all_or = 0, all_and = 3;
    GroupMemoryBarrierWithGroupSync();
    const uint tri = start + group.x;
    const ByteAddressBuffer b = shapes[first];
    const uint4 r = b.Load4(part * 32);   // its record: vertices, indices, stride, texture
    const uint3 v = r.x + b.Load3(r.y + tri * 12) * r.z;
    const float3 alphas = float3(b.Load(v.x + 24) >> 24, b.Load(v.y + 24) >> 24, b.Load(v.z + 24) >> 24) / 255;
    const bool textured = r.w != 0xFFFFFFFF;
    float2 uv[3] = {float2(0, 0), float2(0, 0), float2(0, 0)};
    float coarse = 0;
    uint levels = 1;
    int2 size[kFinest];
    [unroll] for (uint z = 0; z < kFinest; ++z) size[z] = 1;
    if (textured) {
        uv[0] = asfloat(b.Load2(v.x + 28));
        uv[1] = asfloat(b.Load2(v.y + 28));
        uv[2] = asfloat(b.Load2(v.z + 28));
        coarse = log2(max(0.25 * asfloat(b.Load(part * 32 + 16)), 1e-6));
        [unroll] for (uint m = 0; m < kFinest; ++m) {
            uint x, y;
            images[first + 1 + r.w].GetDimensions(m, x, y, levels);
            size[m] = int2(x, y);
        }
    }
    const uint words = max(1u << (2 * level) >> 4, 1u), mine = max(words / 16, 1u);   // 16 small triangles a word
    uint seen_or = 0, seen_and = 3;
    for (uint n = 0; n < mine && thread < words; ++n) {
        const uint word = thread * mine + n;
        uint bits = 0;
        for (uint k = 0; k < 16; ++k) {
            float2 c[3];
            corners(word * 16 + k, c);
            float a[3];
            float2 at[3];
            [unroll] for (uint i = 0; i < 3; ++i) {
                const float3 w = float3(1 - c[i].x - c[i].y, c[i].x, c[i].y);
                a[i] = dot(alphas, w);
                at[i] = uv[0] * w.x + uv[1] * w.y + uv[2] * w.z;
            }
            float texel = 1;
            if (textured) texel = images[first + 1 + r.w].SampleLevel(wrap, (at[0] + at[1] + at[2]) / 3, coarse).a;
            const bool solid = saturate(4 * texel * (a[0] + a[1] + a[2]) / 3) >= kRule;
            const float least = 4 * min(a[0], min(a[1], a[2])), most = 4 * max(a[0], max(a[1], a[2]));
            bool agreed = solid ? least >= kRule : true;
            if (!textured) agreed = solid ? least >= kRule : most < kRule;
            for (uint m = 0; textured && agreed && m < min(levels, kFinest); ++m) {
                const float2 low = min(at[0], min(at[1], at[2])) * size[m] - 0.5, high = max(at[0], max(at[1], at[2])) * size[m] - 0.5;
                const int2 from = int2(floor(low)), to = int2(floor(high)) + 1;   // every texel a linear read in it can touch
                if (any(to - from > kMostTexels)) {
                    agreed = false;
                    break;
                }
                for (int y = from.y; y <= to.y && agreed; ++y)
                    for (int x = from.x; x <= to.x && agreed; ++x) {
                        const int2 wrapped = ((int2(x, y) % size[m]) + size[m]) % size[m];
                        const float t = images[first + 1 + r.w].Load(int3(wrapped, m)).a;
                        agreed = solid ? least * t >= kRule : most * t < kRule;
                    }
            }
            const uint state = (agreed ? 0 : 2) | (solid ? 1 : 0);
            bits |= state << (2 * k);
            seen_or |= state;
            seen_and &= state;
        }
        states.Store(((base + tri) * words + word) * 4, bits);
    }
    if (thread < words) {
        InterlockedOr(all_or, seen_or);
        InterlockedAnd(all_and, seen_and);
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0)   // (the four that are all one mark: -1 open, -2 solid, -3 ask/open, -4 ask/solid)
        indices.Store((base + tri) * 4, all_or == all_and ? uint(-1 - int(all_or)) : base + tri);
}
