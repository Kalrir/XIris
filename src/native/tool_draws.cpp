// (local zonecull wx20) See tool_draws.hpp.
#include "tool_draws.hpp"
#include "xi.hpp"
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

namespace xi12::tool_draws {
std::atomic<bool> quiet{false};
namespace {
std::mutex lock;
std::condition_variable woken;
std::string noted;
bool changed = false, started = false;

// Plugins whose draw callbacks were read in the running game: empty, or XIUI+'s, which does nothing for a flat picture
// that is not a copy of the scene (game_draw_up leaves those to Ashita).
bool checked_plugin(const wchar_t *name) {
    static const wchar_t *const known[] = { L"addons.dll", L"screenshot.dll", L"hardwaremouse.dll", L"nameplate.dll", L"packetflow.dll",
        L"sequencer.dll", L"thirdparty.dll", L"boussole_helper.dll", L"truefps.dll", L"occlude3d.dll", L"stylist.dll", L"xiuiplus.dll",
        L"discordrpc.dll" };   // (wx21: its draw callbacks read in the file, each only returns)
    return std::any_of(std::begin(known), std::end(known), [&](const wchar_t *k) { return !_wcsicmp(k, name); });
}
std::string narrow(const std::wstring &s) {
    std::string out;
    for (const wchar_t c : s) out += c < 128 ? char(c) : '?';
    return out;
}
// The first plugin that is not on the list; empty: none.
std::string unknown_plugin() {
    std::vector<HMODULE> modules(1024);
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), DWORD(modules.size() * sizeof(HMODULE)), &bytes)) return "(unreadable)";
    for (size_t i = 0, n = (std::min)(size_t(bytes) / sizeof(HMODULE), modules.size()); i < n; ++i) {
        wchar_t path[MAX_PATH];
        const DWORD length = GetModuleFileNameW(modules[i], path, MAX_PATH);
        if (!length || length >= MAX_PATH) continue;
        const std::filesystem::path file(path);
        if (!_wcsicmp(file.parent_path().filename().c_str(), L"plugins") && !checked_plugin(file.filename().c_str())) return narrow(file.filename().wstring());
    }
    return {};
}
bool names_draws(const std::filesystem::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;   // (Lua could not load it either)
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text.find("d3d_dp") != std::string::npos || text.find("d3d_di") != std::string::npos;   // d3d_dp, _dpup, _dip, _dipup
}
// Whether a folder's Lua names a draw event; true also where the add-on's own folder cannot be read. Folders inside it
// that are hidden or a checkout of something else (a .git of their own: one add-on keeps 3600 files of those) are not its code.
bool folder_names_draws(const std::filesystem::path &folder, bool top = true) {
    std::error_code error;
    std::filesystem::directory_iterator at(folder, error), end;
    if (error) return top;
    for (; at != end; at.increment(error)) {
        if (error) return top;
        const auto &path = at->path();
        std::error_code ignored;
        if (at->is_directory(ignored)) {
            if (path.filename().native()[0] == L'.' || std::filesystem::exists(path / L".git", ignored)) continue;
            if (folder_names_draws(path, false)) return true;
        } else if (!_wcsicmp(path.extension().c_str(), L".lua") && names_draws(path)) return true;
    }
    return top && error;
}
// Why the pictures have to go through Ashita; empty: nothing listens.
std::string listener(const std::string &list) {
    const HMODULE ashita = GetModuleHandleW(L"Ashita.dll");
    wchar_t path[MAX_PATH];
    const DWORD length = ashita ? GetModuleFileNameW(ashita, path, MAX_PATH) : 0;
    if (!length || length >= MAX_PATH) return "Ashita not found";
    const auto root = std::filesystem::path(path).parent_path() / L"addons";
    if (folder_names_draws(root / L"libs")) return "the add-ons' shared files";
    for (size_t at = 0; at < list.size();) {
        const size_t end = (std::min)(list.find('|', at), list.size());
        const std::string name = list.substr(at, list.substr(at, end - at).rfind(' '));
        at = end + 1;
        if (name.empty() || name.find_first_of("\\/:.") != std::string::npos) return "an add-on's name";
        if (folder_names_draws(root / std::filesystem::path(name))) return name;
    }
    return {};
}
void watch() {
    std::string list, addon = "not looked at yet", told = "-";
    for (;;) {
        bool look = false;
        {
            std::unique_lock<std::mutex> hold(lock);
            woken.wait_for(hold, std::chrono::seconds(5), [] { return changed; });
            if (changed) list = noted, changed = false, look = true;
        }
        if (look) {
            try { addon = listener(list); } catch (...) { addon = "(unreadable)"; }
        }
        const std::string plugin = unknown_plugin(), why = !addon.empty() ? "add-on: " + addon : !plugin.empty() ? "plugin: " + plugin : std::string();
        quiet = why.empty();
        if (why != told) {
            told = why;
            if (why.empty()) log("native: flat pictures drawn directly: no add-on or plugin listens for them");
            else log("native: flat pictures go through Ashita (%s)", why.c_str());
        }
    }
}
}
void note_addons(const std::string &list) {
    std::lock_guard<std::mutex> hold(lock);
    if (noted == list) return;
    quiet = false;   // (until the new list is read)
    noted = list, changed = true;
    if (!started)
        try {
            std::thread(watch).detach();
            started = true;
        } catch (const std::exception &) {   // (no thread to be had: the pictures keep going through Ashita)
        }
    woken.notify_one();
}
}
