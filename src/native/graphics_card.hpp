// Which graphics card XIris draws with: the one with the most memory of its own that can really draw (issue 361).
//
// A virtual display (Parsec, Sunshine) is in Windows' list as a copy of the card that draws for it: the same name, maker
// and memory, and no flag of its own. A device made on the copy works, but NVIDIA's NGX refuses it ("unsupported hw
// detected", 0xBAD00001), so DLSS was gone whenever the copy came first. Only the kernel's own record tells them apart.
#pragma once
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <dxgi1_6.h>
#include <climits>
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

// `rank`: the card's place in Windows' own order, the fastest first (rank_cards). `failed`: Direct3D 12 did not start on
// it, so it is left out of the next choice.
struct Card { DXGI_ADAPTER_DESC1 desc; bool display_only; UINT rank = UINT_MAX; bool failed = false; };

// Where Windows can say (Windows 10 1803 and later); else the cards stay as they are, all ranked alike.
inline void rank_cards(IDXGIFactory1 *factory, std::vector<Card> &cards) {
    IDXGIFactory6 *orders = nullptr;
    if (FAILED(factory->QueryInterface(IID_PPV_ARGS(&orders)))) return;
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; SUCCEEDED(orders->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))); ++i) {
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        a->Release();
        for (Card &c : cards)
            if (c.desc.AdapterLuid.LowPart == d.AdapterLuid.LowPart && c.desc.AdapterLuid.HighPart == d.AdapterLuid.HighPart) c.rank = i;
    }
    orders->Release();
}

// The place in the list, or -1. The game is a 32-bit program, which is told of 3 GB at most (an RTX 5090's too), so cards
// with more say the same: of those with as much, the one Windows ranks first, else the first listed.
// `vendor` (diagnostic builds): only that maker's, whatever its memory.
inline int choose_card(const std::vector<Card> &cards, UINT vendor = 0) {
    int chosen = -1;
    SIZE_T best = 0;
    for (size_t i = 0; i < cards.size(); ++i) {
        const DXGI_ADAPTER_DESC1 &d = cards[i].desc;
        if (cards[i].display_only || cards[i].failed || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (vendor && d.VendorId != vendor)) continue;
        if (d.DedicatedVideoMemory > best || (vendor && chosen < 0) ||
            (chosen >= 0 && d.DedicatedVideoMemory == best && cards[i].rank < cards[chosen].rank)) {
            chosen = int(i);
            best = d.DedicatedVideoMemory;
        }
    }
    return chosen;
}
}
