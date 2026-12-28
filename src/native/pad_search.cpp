#include "pad_search.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <xinput.h>
#include <chrono>
#include <cwchar>
#include <exception>

namespace xi12::native {
namespace {
bool redirect(uintptr_t site, uintptr_t to) { const auto relative = uint32_t(to - site - 5); return game::write_code(site + 1, &relative, 4); }
template <class T> T &at(uintptr_t address) { return *reinterpret_cast<T *>(address); }
// A number for the game controllers plugged in, another when one comes or goes; 0: none. Xbox ones (IG_ in their name) only
// when asked for.
uint64_t controllers(bool xbox) {
    RAWINPUTDEVICELIST list[256]; UINT room = 256;
    const UINT n = GetRawInputDeviceList(list, &room, sizeof *list);
    if (n == UINT(-1)) return 0;
    uint64_t sum = 0;
    for (UINT i = 0; i < n; ++i) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{}; info.cbSize = sizeof info; UINT size = sizeof info;
        if (int(GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &size)) <= 0) continue;
        if (info.hid.usUsagePage != 1 || (info.hid.usUsage != 4 && info.hid.usUsage != 5)) continue;   // joystick, gamepad
        wchar_t name[512]{}; size = 511;
        if (!xbox && int(GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICENAME, name, &size)) > 0 && wcsstr(name, L"IG_")) continue;
        const uint64_t handle = reinterpret_cast<uintptr_t>(list[i].hDevice);
        sum += handle * handle + 1;
    }
    return sum;
}
}
PadSearch *PadSearch::live_ = nullptr;
PadSearch::Search PadSearch::search_ = nullptr;
void PadSearch::init(HWND window) {
    PadSearchCall found{};
    if (const char *missing = discover_pad_search(ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"))), found)) {
        log("native: the game's gamepad search is left as it is (%s not found)", missing); return;
    }
    search_ = reinterpret_cast<Search>(found.search);
    if (!redirect(found.call, reinterpret_cast<uintptr_t>(&hook))) return;
    site_ = found;
    window_ = window;
    live_ = this;
    log("native: the game's gamepad search waits for a controller to be plugged in");
}
void PadSearch::shutdown() {
    if (thread_.joinable()) {
        { std::lock_guard lock(mutex_); stop_ = true; }
        wake_.notify_all();
        thread_.join();
    }
    if (live_ != this) return;
    live_ = nullptr;   // (someone else's call into ours passes on)
    if (site_.call + 5 + *reinterpret_cast<const uint32_t *>(site_.call + 1) == reinterpret_cast<uintptr_t>(&hook)) redirect(site_.call, site_.search);
}
bool PadSearch::xinput() const { return at<uint8_t>(site_.xinput) && at<uint32_t>(site_.read); }
bool PadSearch::chosen() const { const auto *id = &at<uint32_t>(site_.chosen); return id[0] || id[1] || id[2] || id[3]; }
void PadSearch::look() {
    // XInputGetCapabilities, not XInputGetState: add-ons follow the second, and it is the game's thread they expect there.
    HMODULE dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) dll = LoadLibraryExW(L"xinput9_1_0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto ask = dll ? reinterpret_cast<decltype(&XInputGetCapabilities)>(GetProcAddress(dll, "XInputGetCapabilities")) : nullptr;
    std::unique_lock lock(mutex_);
    while (!stop_) {
        if (!wanted_) { wake_.wait(lock); continue; }
        lock.unlock();
        int user = none;
        XINPUT_CAPABILITIES is{};
        for (DWORD i = 0; ask && i < XUSER_MAX_COUNT && user == none; ++i) if (ask(i, 0, &is) == ERROR_SUCCESS) user = int(i);
        lock.lock();
        if (wanted_) found_ = user;
        if (!stop_) wake_.wait_for(lock, std::chrono::seconds(1));
    }
}
void PadSearch::frame() {
    if (live_ != this) return;
    const auto input = at<uintptr_t>(site_.input);
    const bool on = at<uint8_t>(site_.enabled) != 0;
    if (!on) pads_ = 0;   // (switched on again, it searches once whatever is plugged in)
    const bool want = on && input && xinput() && !at<uint8_t>(input + site_.connected) && !at<uint32_t>(input + site_.device);
    if (want != wanted_) {   // (written on this thread alone)
        { std::lock_guard lock(mutex_); wanted_ = want; found_ = unknown; }
        if (want && !thread_.joinable() && !failed_) {
            try { thread_ = std::thread([this] { look(); }); }
            catch (const std::exception &) { failed_ = true; }
        }
        wake_.notify_all();
    }
    const int user = found_;
    if (!want || user < 0 || (chosen() && controllers(false))) return;   // (one is named and there are others: the game's search tells which)
    at<int32_t>(input + site_.user) = user;
    at<uint8_t>(input + site_.connected) = 1;
    log("native: the game has Xbox controller %d", user + 1);
}
void PadSearch::search(void *input) {
    const bool xbox = xinput();
    const int user = xbox && !failed_ ? found_.load() : none;
    if (user == unknown) return;   // (the thread has not looked yet)
    const uint64_t pads = controllers(!xbox || failed_);
    if (!pads) { pads_ = 0; behind_ = false; return; }
    const bool front = GetForegroundWindow() == window_;
    if (pads == pads_ && !(front && behind_)) return;
    pads_ = pads;
    behind_ = !front;
    const auto start = GetTickCount64();
    if (user >= 0 || failed_) search_(input);   // the whole search
    else {   // as with XInput off: no WMI
        auto &setting = at<uint8_t>(site_.xinput), &helper = at<uint8_t>(uintptr_t(input) + site_.helper);
        const uint8_t was[2]{setting, helper};
        setting = helper = 0;
        search_(input);
        setting = was[0]; helper = was[1];
    }
    log("native: the game searched for a gamepad %s (%llu ms): %s", front ? "in front" : "behind another window", GetTickCount64() - start,
        at<uint32_t>(uintptr_t(input) + site_.device) || at<uint8_t>(uintptr_t(input) + site_.connected) ? "found" : "none");
}
void __fastcall PadSearch::hook(void *input, void *) {
    if (live_) live_->search(input); else search_(input);
}
}
