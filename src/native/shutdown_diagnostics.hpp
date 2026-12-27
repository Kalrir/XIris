#pragma once

namespace xi12::native::shutdown_diagnostics {
// The inspection build only (XI12_SCENE_DEBUG), for our own tests: at heap damage it writes a dump of the game's memory,
// which can hold the player's login. In the build players get, none of it is compiled and the stages below are nothing.
#ifdef XI12_SCENE_DEBUG
// Opt-in only. The handler remains resident until process termination so it can
// observe failures after the D3D device's final Release.
bool start(const wchar_t *directory);
void checkpoint(const char *stage);
#else
inline void checkpoint(const char *) {}
#endif
}
