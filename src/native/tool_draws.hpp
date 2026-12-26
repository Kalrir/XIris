#pragma once
// (local zonecull wx20) The game's text and window pictures are hundreds of small draws a frame, and Ashita shows each one
// to every plugin and every add-on (its add-ons plugin looks up "does it listen for draws?" once per add-on per draw).
// Where nothing in the game listens, Device::game_draw_up hands those pictures to XIris directly.
#include <atomic>
#include <string>

namespace xi12::tool_draws {
// True while it is known that no add-on names a draw event and every plugin is one checked to do nothing with these
// pictures. False until then, and always without our Ashita add-on's list.
extern std::atomic<bool> quiet;
// The add-ons in the game ("name version|name version|..."), whenever they change. Read on a thread of its own, which
// also looks at the plugins every few seconds.
void note_addons(const std::string &list);
}
