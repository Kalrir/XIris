#pragma once
#include "client_discovery.hpp"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace xi12::native {
// With its gamepad on and none connected, the game searches for one every 91 frames and stands still for up to half a second
// each time, most of it asking Windows' WMI which controllers are Xbox ones. Here:
// - An Xbox (XInput) controller is looked for on a thread of our own while the game has none, and the game is given its
//   number as the search would have: nothing waits.
// - Any other controller (DirectInput) the game has to set up itself: its search runs without the WMI question, once when
//   such a controller is plugged in or out, and once more in front after one made behind another window (Ashita tells a game
//   there that no gamepad is connected; games started together stayed without theirs until it was plugged in again).
// - With neither there is no search. The game's two others (at the start and from its settings) are left alone.
class PadSearch {
public:
    ~PadSearch() { shutdown(); }
    void init(HWND window);   // the game's window
    void shutdown();
    void frame();   // once a frame, on the game's thread
private:
    using Search = void (__thiscall *)(void *input);
    static void __fastcall hook(void *input, void *);
    void search(void *input);
    bool xinput() const;   // the game reads Xbox controllers through XInput (its setting, and its helper file loaded)
    bool chosen() const;   // the player's settings name one controller
    void look();           // the thread
    static PadSearch *live_;
    static Search search_;
    PadSearchCall site_{};
    HWND window_ = nullptr;
    uint64_t pads_ = 0;      // the DirectInput controllers plugged in at the last search; 0: none
    bool behind_ = false;    // the last search ran behind another window
    static constexpr int unknown = -2, none = -1;
    std::atomic<int> found_{unknown};   // the first connected Xbox controller's number
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool wanted_ = false, stop_ = false, failed_ = false;
};
}
