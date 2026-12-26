// Which graphics card XIris draws with: the one with the most memory of its own that can really draw (issue 361).
//
// A virtual display (Parsec, Sunshine) is in Windows' list as a copy of the card that draws for it: the same name, maker
// and memory, and no flag of its own. A device made on the copy works, but NVIDIA's NGX refuses it ("unsupported hw
// detected", 0xBAD00001), so DLSS was gone whenever the copy came first. Only the kernel's own record tells them apart.
#pragma once
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <dxgi.h>
#include <vector>

namespace xi12::native {
// True only when Windows says so: a query that fails, or answers with nothing (Wine), leaves the card in.
inline bool display_only(const LUID &luid) {
    const HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    if (!gdi) return false;
    const auto open = reinterpret_cast<decltype(&D3DKMTOpenAdapterFromLuid)>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
    const auto query = reinterpret_cast<decltype(&D3DKMTQueryAdapterInfo)>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    const auto close = reinterpret_cast<decltype(&D3DKMTCloseAdapter)>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    bool only = false;
    D3DKMT_OPENADAPTERFROMLUID card{};
    card.AdapterLuid = luid;
    if (open && query && close && open(&card) >= 0) {
        D3DKMT_ADAPTERTYPE type{};
        D3DKMT_QUERYADAPTERINFO ask{};
        ask.hAdapter = card.hAdapter;
        ask.Type = KMTQAITYPE_ADAPTERTYPE;
        ask.pPrivateDriverData = &type;
        ask.PrivateDriverDataSize = sizeof type;
        only = query(&ask) >= 0 && type.Value && !type.RenderSupported;
        const D3DKMT_CLOSEADAPTER done{card.hAdapter};
        close(&done);
    }
    FreeLibrary(gdi);
    return only;
}

struct Card { DXGI_ADAPTER_DESC1 desc; bool display_only; };

// The place in the list, or -1. `vendor` (diagnostic builds): only that maker's, whatever its memory.
inline int choose_card(const std::vector<Card> &cards, UINT vendor = 0) {
    int chosen = -1;
    SIZE_T best = 0;
    for (size_t i = 0; i < cards.size(); ++i) {
        const DXGI_ADAPTER_DESC1 &d = cards[i].desc;
        if (cards[i].display_only || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (vendor && d.VendorId != vendor)) continue;
        if (d.DedicatedVideoMemory > best || (vendor && chosen < 0)) {
            chosen = int(i);
            best = d.DedicatedVideoMemory;
        }
    }
    return chosen;
}
}
