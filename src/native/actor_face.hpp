#pragma once
// (local zonecull wx54) Where a character's face is, so that rain, frost and sand stay off it (pipeline.cpp's emit_sun_term_ps).
// The playable races' skeletons (their NPCs' too) each have a head bone, told here by the skeleton's bone count and that
// bone's parent and place; the face is the front of the head from the chin to the hairline, in the head's own axes, so it
// follows every pose. Any other body has none. Measured from the game's own face models.
#include <cmath>
#include <cstdint>
#include <cstring>
namespace xi12::native {
struct FaceRig {
    uint16_t bones; uint8_t head, parent;
    float place[3];              // the head bone's place on its parent
    float ahead[3], down[3];     // the ways out of the face and down it, in the bone's axes
    float front, top, bottom;    // the face: farther ahead than `front`, between `top` (the hairline) and `bottom` (the chin), in units
};
inline constexpr FaceRig kFaceRigs[]{
    {94, 52, 51, {0.12795f, 0.00000f, 0.00000f}, {0.1736f, -0.9848f, -0.0000f}, {-0.9848f, -0.1736f, 0.0000f}, 0.030f, -0.085f, 0.080f},   // HumeM
    {97, 30, 29, {0.09901f, 0.00000f, 0.00000f}, {-0.0000f, -1.0000f, -0.0000f}, {-1.0000f, 0.0000f, 0.0000f}, 0.030f, -0.090f, 0.070f},   // HumeF
    {99, 30, 29, {0.18706f, 0.00000f, 0.00000f}, {0.2031f, -0.9792f, 0.0000f}, {-0.9792f, -0.2031f, 0.0000f}, 0.030f, -0.085f, 0.080f},   // ElvM
    {99, 57, 56, {0.16690f, 0.00000f, 0.00000f}, {0.4737f, -0.8807f, -0.0000f}, {-0.8807f, -0.4737f, 0.0000f}, 0.030f, -0.110f, 0.070f},   // ElvF
    {93, 7, 6, {0.06809f, 0.00000f, 0.00000f}, {0.1599f, -0.9871f, -0.0000f}, {-0.9871f, -0.1599f, 0.0000f}, 0.070f, -0.115f, 0.060f},   // Taru
    {108, 40, 39, {0.09901f, 0.00000f, 0.00000f}, {-0.0000f, -1.0000f, -0.0000f}, {-1.0000f, 0.0000f, 0.0000f}, 0.030f, -0.090f, 0.070f},   // Mithra
    {107, 40, 39, {0.15289f, 0.00000f, 0.00000f}, {0.1650f, -0.9863f, -0.0000f}, {-0.9863f, -0.1650f, 0.0000f}, 0.060f, -0.090f, 0.090f},   // Galka
};
// The skeleton at `bones` (its first bone's record; 30 bytes each: the parent, a byte, a turn of four floats, a place): its row, -1 none.
inline int face_rig(uint16_t count, const uint8_t *bones) {
    for (size_t i = 0; i < sizeof kFaceRigs / sizeof *kFaceRigs; ++i) {
        const FaceRig &r = kFaceRigs[i];
        if (r.bones != count) continue;
        const uint8_t *bone = bones + r.head * 30u;
        float place[3];
        std::memcpy(place, bone + 18, sizeof place);
        if (bone[0] == r.parent && std::fabs(place[0] - r.place[0]) + std::fabs(place[1] - r.place[1]) + std::fabs(place[2] - r.place[2]) < 1e-3f) return int(i);
    }
    return -1;
}
// The face now, from its head bone's matrix (16 floats, row vectors): two rows a point is measured by, in the world. The
// first: under 0 behind the face, over 1 on it; the second: -1 the hairline, 1 the chin.
struct ActorFace { bool on = false; float row[2][4]{}; };
inline ActorFace actor_face(const FaceRig &r, const float *bone) {
    ActorFace f;
    const float size = bone[0] * bone[0] + bone[1] * bone[1] + bone[2] * bone[2];
    if (!(size > 1e-6f) || !std::isfinite(size)) return f;
    const float half = 0.5f * (r.bottom - r.top), mid = 0.5f * (r.bottom + r.top), edge = 0.025f;
    for (int k = 0; k < 2; ++k) {
        const float *way = k ? r.down : r.ahead, by = 1.f / (k ? half : edge);
        float at = 0;
        for (int c = 0; c < 3; ++c) {
            f.row[k][c] = (way[0] * bone[c] + way[1] * bone[4 + c] + way[2] * bone[8 + c]) / size * by;
            at += f.row[k][c] * bone[12 + c];
        }
        f.row[k][3] = -at - (k ? mid * by : r.front * by - 0.5f);
    }
    f.on = std::isfinite(f.row[0][3] + f.row[1][3]);
    return f;
}
inline ActorFace face_drawn;   // the body's being drawn (OwnedActorRenderer::render; the render thread's)
}
