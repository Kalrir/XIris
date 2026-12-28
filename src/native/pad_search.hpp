#pragma once
#include "client_discovery.hpp"
#include <windows.h>

namespace xi12::native {
// With its gamepad on and none connected, the game searches for one every 91 frames and stands still for a quarter of a second
// each time. Here that search only runs when an input device was plugged in or out since the last one, and once more in front
// after one made behind another window: Ashita tells a game there that no gamepad is connected (games started together stayed
// without theirs until it was plugged in again). Its two other searches (at the start and from its settings) are left alone.
class PadSearch {
public:
    ~PadSearch() { shutdown(); }
    void init(HWND window);   // the game's window
    void shutdown();
    void frame();   // once a frame
private:
    using Search = void (__thiscall *)(void *input);
    static void __fastcall hook(void *input, void *);
    static PadSearch *live_;
    static Search search_;
    PadSearchCall site_{};
    uint64_t devices_ = 0;   // what was plugged in at the last search; 0: search at the next call
    bool behind_ = false;    // the last search ran behind another window
    HWND window_ = nullptr;
};
}
