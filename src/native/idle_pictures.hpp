#pragma once
// How long the lighting helper's pictures are kept once nothing wants them. Switching the lighting off and on, or going to
// another window and back, brings them back at once, so they are not let go straight away; but kept without a limit they
// held up to two gigabytes of a graphics card nobody was using until the game closed. The decision alone, no graphics
// (tests/look-settings-test.cpp); look_helper.inl's helper_idle acts on it.
#include "look_settings.hpp"
#include <cstdint>

namespace xi12::native {
struct IdlePictures {
    // As long as the helper keeps its shadow maps (look_role.cpp's kMapsKeepMs): past a cutscene, a menu or a look at
    // another window, so windows switched back and forth every few seconds never let go of anything.
    static constexpr uint64_t keep_ms = 30000;
    uint64_t since = 0;   // when they were first held with nothing wanting them (0: wanted, or none held)
    // Once a frame, in milliseconds: true once they have gone unwanted for keep_ms (until the caller holds none).
    bool due(bool held, bool wanted, uint64_t now) {
        if (!held || wanted) { since = 0; return false; }
        if (!since) since = now ? now : 1;
        return now >= since + keep_ms;
    }
};
// What wants them, from the look a frame uses (after look_effective, and after a background window's pause has cleared it):
// anything the helper does, and bounce light alone.
inline bool wants_pictures(const LookOptions &o) { return o.helper != 0; }
inline bool wants_bounce(const LookOptions &o) { return o.look && o.sun && o.sun_bounce; }
}
