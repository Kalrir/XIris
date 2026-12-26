#pragma once
// (local zonecull weather, step 2) Rain, snow, lightning, blown leaves and dust over the finished result: look_weather.hlsl's draws, blended
// onto it at its own size, after the grain remover or the upscaler and before DLSS 5 and frame generation. A drop is thin,
// fast and has no motion vectors, which is what a history takes for noise and smears; over the finished picture it is
// exact and costs no history. Nothing is recorded with no rain, snow or lightning in the slot (Slot::weather).
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>
#include "look_protocol.hpp"

namespace xi12::look {
class WeatherDraw {
public:
    struct Inputs {
        ID3D12Resource *result;      // the finished result, in UNORDERED_ACCESS (left there); a render target too, or nothing is drawn
        ID3D12Resource *depth;       // the game's depth, in NON_PIXEL_SHADER_RESOURCE (left there)
        ID3D12Resource *surface;     // our scenery's surface (R32G32_UINT, a slice a view), in COMMON (left there); null: none (dust lies the same everywhere)
        ID3D12Resource *cells;       // the rain map, in UNORDERED_ACCESS (left there); null: none (no shelter, no splashes)
        D3D12_GPU_VIRTUAL_ADDRESS lamps;   // the job's lamp block (look_lamps.hlsli); 0: none
        uint32_t render_width, render_height;   // the depth as drawn
        const Slot *slot;
        unsigned ring;               // the job's ring slot (below the count open took)
    };
    // The root signature and the buffers, for `rings` jobs in flight.
    HRESULT open(ID3D12Device *dev, unsigned rings, uint32_t lamp_block);
    HRESULT programs(DXGI_FORMAT format);   // the draws' programs for a result in `format` (each format once; draw asks too)
    bool ready() const { return root_ != nullptr; }
    // Whether this slot has anything to draw.
    static bool wanted(const Slot &slot);
    // Whether it drew. The caller's root signature, heaps and pipeline are changed.
    bool draw(ID3D12GraphicsCommandList *list, const Inputs &in);
    const char *why() const { return why_; }   // what the last draw came to (the caller logs each change)
private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    struct Piece { float a[3], light, b[3], width; };
    static constexpr unsigned kPieces = 256;
    void bolt(uint32_t seed, float way);
    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> rain_, snow_, leaf_, dust_, splash_, veil_, flash_, glow_, bolt_;
    ComPtr<ID3D12DescriptorHeap> views_, targets_;
    ComPtr<ID3D12Resource> buffer_;   // (upload: each ring slot's constants and bolt; then an empty lamp block)
    ComPtr<ID3D12Resource> no_cells_; // (zeros as large as the rain map, read where there is none)
    uint8_t *mapped_ = nullptr;
    unsigned rings_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    HRESULT made_ = S_OK;             // (the programs for format_)
    std::vector<Piece> pieces_;       // the bolt of `bolt_seed_`
    uint32_t bolt_seed_ = 0;
    float wind_[2]{};                 // the wind without its gusts (the far rain's lean)
    // (local zonecull wx24) The flakes' own movement: only the part of the wind that blows across the look, eased over a
    // turn of the camera and summed up here, so nothing jumps; `flake_lean_` the same, slower, for the far snow.
    double flake_at_[3]{}, flake_clock_ = -1;
    float flake_wind_[2]{}, flake_lean_[2]{};
    const char *why_ = "";
};
}
