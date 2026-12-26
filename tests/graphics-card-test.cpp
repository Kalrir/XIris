// Which graphics card XIris draws with (src/native/graphics_card.hpp), offline: never a virtual display's copy of the
// card, wherever it is in Windows' list (issue 361). This PC's own cards too, in both orders.
#include "graphics_card.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#pragma comment(lib, "dxgi.lib")
using namespace xi12::native;
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
Card card(UINT vendor, SIZE_T memory, bool display_only = false, UINT flags = 0) {
    Card c{};
    c.desc.VendorId = vendor;
    c.desc.DedicatedVideoMemory = memory;
    c.desc.Flags = flags;
    c.display_only = display_only;
    return c;
}
}

int main() {
    const Card real = card(0x10DE, 16000), copy = card(0x10DE, 16000, true), weaker = card(0x1002, 2000);
    const Card software = card(0x1414, 99000, false, DXGI_ADAPTER_FLAG_SOFTWARE);
    CHECK(choose_card({real, weaker, copy}) == 0);
    CHECK(choose_card({copy, weaker, real}) == 2);
    CHECK(choose_card({copy, copy, real}) == 2);
    CHECK(choose_card({software, weaker}) == 1);
    CHECK(choose_card({real, real}) == 0);      // two of the same card: the first, as before
    CHECK(choose_card({copy, software}) == -1);
    CHECK(choose_card({}) == -1);
    CHECK(choose_card({real, weaker}, 0x1002) == 1);
    CHECK(choose_card({real}, 0x1002) == -1);

    std::vector<Card> cards;
    IDXGIFactory1 *factory = nullptr;
    unsigned copies = 0;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        IDXGIAdapter1 *a = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
            Card c{};
            a->GetDesc1(&c.desc);
            a->Release();
            c.display_only = display_only(c.desc.AdapterLuid);
            copies += c.display_only;
            cards.push_back(c);
        }
        factory->Release();
    }
    const int first = choose_card(cards);
    std::reverse(cards.begin(), cards.end());
    const int last = choose_card(cards);
    CHECK((first < 0) == (last < 0));
    if (last >= 0) CHECK(!cards[last].display_only);
    CHECK(!display_only(LUID{0xFFFFFFFF, 0x7FFFFFFF}));   // no such card: nothing said, so nothing left out
    std::printf("graphics card: %u checks passed (%zu here, %u of them a virtual display's copy)\n", checks, cards.size(), copies);
}
