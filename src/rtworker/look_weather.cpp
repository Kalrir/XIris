// (local zonecull weather, step 2) look_weather.hpp.
#include "look_weather.hpp"
#include "look_weather_moves.hlsli"   // (where the movement and the clock wrap)
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include "look_weather_rain_vs.h"
#include "look_weather_snow_vs.h"
#include "look_weather_fall_ps.h"
#include "look_weather_leaf_vs.h"
#include "look_weather_dust_ps.h"
#include "look_weather_splash_vs.h"
#include "look_weather_splash_ps.h"
#include "look_weather_screen_vs.h"
#include "look_weather_veil_ps.h"
#include "look_weather_flash_ps.h"
#include "look_weather_glow_ps.h"
#include "look_weather_bolt_vs.h"
#include "look_weather_bolt_ps.h"

namespace xi12::look {
namespace {
// look_weather.hlsl's job.
struct WeatherJob {
    float to_clip[16], to_clip_was[16];
    float eye[4], ahead[4], ray_x[4], ray_y[4], ray_z[4];
    float screen[4], picture[4], depth_map[4];
    float rain[4], rain_at[4], snow[4], snow_at[4], wind[4];
    float sky[4], sun[4], sun_to[4], haze[4], flash[4], bolt[4];
    float water_box[16][4], water_height[16];
    uint32_t counts[4];
    float blown[4], dust[4];
    float flake_at[4], flake_wind[4];
};
static_assert(sizeof(WeatherJob) == 832, "look_weather.hlsl's job");
constexpr UINT64 kJob = 1024, kBolt = 8192, kRingBytes = kJob + 256 + kBolt;   // (a constant buffer lies on 256 bytes)
static_assert(kRingBytes % 256 == 0);
// The most drawn at full rain or snow: near and far drops, near and far flakes, splashes.
constexpr float kRainNear = 5600, kRainFar = 15000, kSnowNear = 11000, kSnowFar = 22000, kSplashes = 2600, kLeavesNear = 2600, kLeavesFar = 9000;
constexpr float kBoltFar = 320;   // how far off a bolt stands (units)
constexpr UINT64 kCells = 256 * 256 * 16;   // the rain map (look_role.cpp's rain_cells_)

void multiply(const float *a, const float *b, float *out) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            float s = 0;
            for (int k = 0; k < 4; ++k)
                s += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = s;
        }
}
void colour(uint32_t rgb, float *out) {
    out[0] = float((rgb >> 16) & 255) / 255, out[1] = float((rgb >> 8) & 255) / 255, out[2] = float(rgb & 255) / 255;
}
float brightness(const float *c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
float held(float v, float lo, float hi) { return v > lo ? (v < hi ? v : hi) : lo; }   // (not a number: lo)
D3D12_RESOURCE_BARRIER change(ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    return b;
}
}

HRESULT WeatherDraw::open(ID3D12Device *dev, unsigned rings, uint32_t lamp_block) {
    dev_ = dev;
    rings_ = rings;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 2, 0, 0};
    D3D12_ROOT_PARAMETER p[5]{};
    p[0].ParameterType = p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    p[1].Descriptor.ShaderRegister = 1;
    p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;   // (the lamps light drops at their corners)
    p[2].ParameterType = p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[3].Descriptor.ShaderRegister = 1;
    p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[4].DescriptorTable = {1, &range};
    p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_DESC desc{5, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
    ComPtr<ID3D12RootSignature> root;
    if (SUCCEEDED(hr))
        hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
    D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, rings * 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (SUCCEEDED(hr))
        hr = dev->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views_));
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, heap.NumDescriptors = rings, heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (SUCCEEDED(hr))
        hr = dev->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets_));
    if (SUCCEEDED(hr)) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = rings * kRingBytes + lamp_block;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES where{D3D12_HEAP_TYPE_UPLOAD};
        hr = dev->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer_));
        if (SUCCEEDED(hr))
            hr = buffer_->Map(0, nullptr, reinterpret_cast<void **>(&mapped_));
        if (SUCCEEDED(hr))
            std::memset(mapped_ + rings * kRingBytes, 0, lamp_block);
    }
    if (SUCCEEDED(hr)) {   // (a new resource holds zeros; its first use as a program's input takes it from COMMON)
        D3D12_RESOURCE_DESC d = buffer_->GetDesc();
        d.Width = kCells;
        const D3D12_HEAP_PROPERTIES where{D3D12_HEAP_TYPE_DEFAULT};
        hr = dev->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&no_cells_));
    }
    if (SUCCEEDED(hr))
        root_ = root;
    return hr;
}

// The draws' programs, for a result in `format` (made at the first rain on it, and again only for another format).
HRESULT WeatherDraw::programs(DXGI_FORMAT format) {
    if (format == format_)
        return made_;
    format_ = format;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = format;
    d.SampleDesc.Count = 1;
    D3D12_RENDER_TARGET_BLEND_DESC &b = d.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlendAlpha = D3D12_BLEND_ZERO, b.DestBlendAlpha = D3D12_BLEND_ONE;
    b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
    const auto make = [&](D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps, D3D12_BLEND from, D3D12_BLEND to, D3D12_BLEND_OP op, ComPtr<ID3D12PipelineState> &out) {
        d.VS = vs, d.PS = ps;
        b.SrcBlend = from, b.DestBlend = to, b.BlendOp = op;
        out.Reset();
        return dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&out));
    };
#define WEATHER_CODE(name) D3D12_SHADER_BYTECODE{kLookWeather_##name, sizeof kLookWeather_##name}
    const D3D12_BLEND one = D3D12_BLEND_ONE, rest = D3D12_BLEND_INV_SRC_ALPHA;
    const D3D12_BLEND_OP add = D3D12_BLEND_OP_ADD;
    HRESULT hr = make(WEATHER_CODE(rain_vs), WEATHER_CODE(fall_ps), one, rest, add, rain_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(snow_vs), WEATHER_CODE(fall_ps), one, rest, add, snow_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(leaf_vs), WEATHER_CODE(fall_ps), one, rest, add, leaf_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(screen_vs), WEATHER_CODE(dust_ps), one, rest, add, dust_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(splash_vs), WEATHER_CODE(splash_ps), one, rest, add, splash_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(screen_vs), WEATHER_CODE(veil_ps), one, rest, add, veil_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(screen_vs), WEATHER_CODE(flash_ps), D3D12_BLEND_DEST_COLOR, one, add, flash_);
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(screen_vs), WEATHER_CODE(glow_ps), format == DXGI_FORMAT_R16G16B16A16_FLOAT ? one : D3D12_BLEND_INV_DEST_COLOR, one, add, glow_);   // (an HDR world's colours pass 1: added there)
    if (SUCCEEDED(hr)) hr = make(WEATHER_CODE(bolt_vs), WEATHER_CODE(bolt_ps), one, one, D3D12_BLEND_OP_MAX, bolt_);
#undef WEATHER_CODE
    return made_ = hr;
}

// A bolt `way` round (radians) by its seed: a crooked line from the clouds down to the ground, each half's middle pushed
// aside by a share of its length, with branches off it that point down and outward and thin out. Made once a strike.
void WeatherDraw::bolt(uint32_t seed, float way) {
    pieces_.clear();
    uint32_t random = seed * 2654435761u | 1u;
    const auto unit = [&] {
        random ^= random << 13, random ^= random >> 17, random ^= random << 5;
        return float(random >> 8) / 16777216.f;
    };
    const float out[2] = {std::cos(way), std::sin(way)}, side[2] = {-out[1], out[0]};
    struct At { float across, up; };   // (in the plane the bolt stands in; up from the eye)
    const auto world = [&](At p, float *to) { to[0] = out[0] * kBoltFar + side[0] * p.across, to[1] = -p.up, to[2] = out[1] * kBoltFar + side[1] * p.across; };
    const auto line = [&](At a, At b, int levels, float light, float width, std::vector<At> &path) {
        path.assign({a, b});
        for (int l = 0; l < levels; ++l) {
            std::vector<At> finer;
            finer.reserve(path.size() * 2);
            for (size_t i = 0; i + 1 < path.size(); ++i) {
                const At p = path[i], q = path[i + 1];
                const float dx = q.across - p.across, dy = q.up - p.up, push = (unit() - 0.5f) * 0.42f, at = 0.4f + 0.2f * unit();
                finer.push_back(p);
                finer.push_back({p.across + dx * at - dy * push, p.up + dy * at + dx * push});
            }
            finer.push_back(path.back());
            path = std::move(finer);
        }
        for (size_t i = 0; i + 1 < path.size() && pieces_.size() < kPieces; ++i) {
            Piece s{};
            world(path[i], s.a), world(path[i + 1], s.b);
            const float along = float(i) / float(path.size());
            s.light = light * (levels < 6 ? 1.f - 0.75f * along : (std::min)(along * 6.f, 1.f));   // (the trunk comes out of the clouds)
            s.width = width * (levels < 6 ? 1.f - 0.5f * along : 1.f);
            pieces_.push_back(s);
        }
    };
    const At top{(unit() - 0.5f) * 70.f, 150.f + 40.f * unit()}, foot{(unit() - 0.5f) * 50.f, -30.f};
    std::vector<At> trunk, path;
    line(top, foot, 6, 1.f, 1.f, trunk);
    const int branches = 6 + int(unit() * 5.f);
    for (int k = 0; k < branches; ++k) {
        const At from = trunk[size_t(8 + unit() * 38.f)];
        const float reach = (from.up + 30.f) * (0.2f + 0.35f * unit()), lean = (unit() < 0.5f ? -1.f : 1.f) * (0.45f + 0.75f * unit());
        const At to{from.across + reach * std::sin(lean), from.up - reach * std::cos(lean)};
        line(from, to, 4, 0.7f, 0.65f, path);
        if (unit() < 0.4f && path.size() > 8) {
            const At off = path[5 + size_t(unit() * 4.f)];
            const float less = reach * 0.4f, turn = lean + (unit() - 0.5f) * 1.4f;
            std::vector<At> twig;
            line(off, {off.across + less * std::sin(turn), off.up - less * std::cos(turn)}, 3, 0.35f, 0.45f, twig);
        }
    }
    bolt_seed_ = seed;
}

bool WeatherDraw::wanted(const Slot &s) {
    return s.weather[7] > 0.5f && (s.weather[2] > 0.f || s.weather[3] > 0.f || s.weather[4] > 0.f || s.weather[21] > 0.f || s.weather[24] > 0.f || s.weather[25] > 0.f || s.weather[26] > 0.f);
}

bool WeatherDraw::draw(ID3D12GraphicsCommandList *list, const Inputs &in) {
    const Slot &s = *in.slot;
    const float *p = s.projection, *v = s.view;
    const D3D12_RESOURCE_DESC result = in.result->GetDesc();
    if (!(result.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))
        return why_ = "not drawn: the result is no render target", false;
    if (!in.render_width || !in.render_height || p[14] == 0 || p[0] == 0 || p[5] == 0 || !std::isfinite(p[14]) || in.ring >= rings_)
        return why_ = "not drawn: no camera", false;
    if (FAILED(programs(result.Format)))
        return why_ = "not drawn: its programs could not be made", false;
    const float width = float(result.Width), height = float(result.Height);
    WeatherJob j{};
    multiply(v, p, j.to_clip);
    // The view is a turn and a move: its inverse is the turn's transpose, and the eye.
    for (int k = 0; k < 3; ++k) {
        j.eye[k] = -(v[12] * v[k * 4] + v[13] * v[k * 4 + 1] + v[14] * v[k * 4 + 2]);
        j.ahead[k] = v[k * 4 + 2] * p[11];
        j.ray_x[k] = v[k * 4] / p[0], j.ray_y[k] = v[k * 4 + 1] / p[5];
        j.ray_z[k] = p[11] * (v[k * 4 + 2] - v[k * 4] * p[8] / p[0] - v[k * 4 + 1] * p[9] / p[5]);
    }
    j.eye[3] = 0.5f * height * std::fabs(p[5]);
    j.ahead[3] = s.weather[16];
    // A streak runs over an exposure of its own (rain a 36th of a second, snow a 60th): the camera's move over that time
    // counts by half (the picture round it has no blur of its own), from the frame before's camera where there is one.
    const float dt = s.weather[17], rain_open = 1.f / 32, snow_open = 1.f / 48;
    std::memcpy(j.to_clip_was, j.to_clip, sizeof j.to_clip);
    if (s.motion_valid && !s.reset && dt > 1e-4f) {
        float was[16];
        multiply(s.previous_view, s.previous_projection, was);
        const float share = 0.5f * held(rain_open / dt, 0.f, 1.5f);
        for (int k = 0; k < 16; ++k)
            if (std::isfinite(was[k])) j.to_clip_was[k] += (was[k] - j.to_clip[k]) * share;
    }
    j.screen[0] = width, j.screen[1] = height, j.screen[2] = 1 / width, j.screen[3] = 1 / height;
    j.picture[0] = float(in.render_width), j.picture[1] = float(in.render_height);
    j.picture[2] = float(in.render_width) / width, j.picture[3] = in.cells ? 1.f : 0.f;
    j.depth_map[0] = p[14], j.depth_map[1] = p[11] * p[10], j.depth_map[2] = p[11];
    const float rain = held(s.weather[2], 0.f, 1.f), snow = held(s.weather[3], 0.f, 1.f);
    const float mean = held(dt / 8.f, 0.f, 1.f);
    for (int k = 0; k < 2; ++k)
        wind_[k] += (s.weather[5 + k] - wind_[k]) * (wind_[k] == 0.f ? 1.f : mean);
    j.rain[0] = rain, j.rain[1] = s.weather[11], j.rain[2] = rain_open, j.rain[3] = std::floor(kRainNear * rain);
    j.snow[0] = snow, j.snow[1] = s.weather[15], j.snow[2] = snow_open, j.snow[3] = std::floor(kSnowNear * snow);
    for (int k = 0; k < 3; ++k)
        j.rain_at[k] = s.weather[8 + k], j.snow_at[k] = s.weather[12 + k];
    j.rain_at[3] = wind_[0], j.snow_at[3] = wind_[1];
    // (local zonecull wx24) A wind along the look, true to life, makes all the snow stream out of one point, left on the left
    // and right on the right: a tunnel round the character (Beaucedine's blizzard facing north, 2026-12-23). So flakes take
    // only what blows across the look, and all fall one way on the picture; a strong wind drives them down twice as fast
    // instead, or a blizzard seen along its wind would fall as slowly as light snow. By the clock: a second eye adds nothing.
    {
        double step = flake_clock_ < 0 ? -1 : double(s.weather[16]) - flake_clock_;
        if (step < -0.5 * weather_moves::kClockWrap) step += weather_moves::kClockWrap;
        const bool fresh = !(step >= 0 && step <= 0.5);
        if (fresh) step = 0;
        flake_clock_ = s.weather[16];
        const float flat = std::sqrt(j.ahead[0] * j.ahead[0] + j.ahead[2] * j.ahead[2]);
        const float along = flat > 0.2f ? (s.weather[5] * j.ahead[0] + s.weather[6] * j.ahead[2]) / (flat * flat) * held((flat - 0.2f) * 4, 0.f, 1.f) : 0.f;
        const float across[2] = {s.weather[5] - j.ahead[0] * along, s.weather[6] - j.ahead[2] * along};
        const float soon = fresh ? 1.f : float(1 - std::exp(-step / 0.8)), late = fresh ? 1.f : float(1 - std::exp(-step / 3.0));
        for (int k = 0; k < 2; ++k) {
            flake_wind_[k] += (across[k] - flake_wind_[k]) * soon;
            flake_lean_[k] += (across[k] - flake_lean_[k]) * late;
        }
        const float fall = s.weather[15] * (1 + 1.1f * held((std::sqrt(wind_[0] * wind_[0] + wind_[1] * wind_[1]) - 2) / 5, 0.f, 1.f));
        const double by[3] = {flake_wind_[0], fall, flake_wind_[1]};
        for (int k = 0; k < 3; ++k) {
            const double v = flake_at_[k] + by[k] * step;
            flake_at_[k] = std::isfinite(v) ? v - weather_moves::kMovedWrap * std::floor(v / weather_moves::kMovedWrap) : 0;
            j.flake_at[k] = float(flake_at_[k]);
        }
        j.flake_at[3] = fall;
        j.flake_wind[0] = flake_wind_[0], j.flake_wind[1] = flake_wind_[1], j.flake_wind[2] = flake_lean_[0], j.flake_wind[3] = flake_lean_[1];
    }
    const uint32_t parts = uint32_t(held(s.weather[19], 0.f, 255.f));
    j.wind[0] = s.weather[5], j.wind[1] = s.weather[6], j.wind[2] = held(s.weather[18], 0.f, 1.f), j.wind[3] = float(parts);
    // The sky's colour round the eye: the dome's rings as the game drew them (the lower half counts twice: what a drop
    // turns toward the eye is mostly the sky behind it), else its open sky's light, else its fog.
    float seen[3]{}, sum = 0;
    const uint32_t rings = (std::min)(s.sky_rings, 16u);
    for (uint32_t i = 0; i < rings; ++i) {
        float c[3];
        colour(s.sky_colour[i], c);
        const float weight = s.sky_height[i] < 0.5f ? 2.f : 1.f;
        for (int k = 0; k < 3; ++k) seen[k] += c[k] * weight;
        sum += weight;
    }
    for (int k = 0; k < 3; ++k)
        j.sky[k] = sum > 0 ? seen[k] / sum : held(s.bounce_sky[k], 0.f, 1.f);
    if (s.fog_colour & 0xFFFFFF) colour(s.fog_colour, j.haze);
    else std::memcpy(j.haze, j.sky, 3 * sizeof(float));
    if (!(brightness(j.sky) > 0.004f)) std::memcpy(j.sky, j.haze, 3 * sizeof(float));
    const float day = held((brightness(j.sky) - 0.08f) / 0.35f, 0.f, 1.f);
    j.sky[3] = day;
    const float *l = s.sun_light, length = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    if (length > 1e-3f && s.sun)
        for (int k = 0; k < 3; ++k)   // (behind rain clouds: less of it the harder it falls)
            j.sun_to[k] = -l[k] / length, j.sun[k] = held(s.shaft_colour[k], 0.f, 1.f) * (0.6f - 0.4f * (std::max)(rain, snow));
    // A flash: at most twice the picture by night and a quarter more by day, on its own colours (never to white by
    // itself: what is dark stays the darkest), and a glow in the clouds of at most a quarter of white.
    const float flash = held(s.weather[4], 0.f, 1.f);
    j.flash[0] = flash * (0.85f - 0.6f * day), j.flash[1] = flash * (0.35f + 0.25f * day);
    j.flash[2] = std::cos(s.weather[22]), j.flash[3] = std::sin(s.weather[22]);
    const float bolt_light = (parts & WeatherBolt) ? held(s.weather[21], 0.f, 1.f) : 0.f;
    j.bolt[0] = held(bolt_light * 1.6f, 0.f, 1.f), j.bolt[1] = kBoltFar, j.bolt[2] = flash * (0.26f - 0.12f * day);
    const uint32_t seed = uint32_t(held(s.weather[20], 0.f, 16777215.f));
    if (bolt_light > 0.f && seed && seed != bolt_seed_)
        bolt(seed, s.weather[22]);
    uint32_t water = 0;   // (the pieces a splash can land on: within 19 units of the eye, each splash looks at them all)
    for (uint32_t i = 0; i < (std::min)(s.water_count, 16u); ++i) {
        const float *w = s.water_box[i];
        if (w[0] > j.eye[0] + 19 || w[2] < j.eye[0] - 19 || w[1] > j.eye[2] + 19 || w[3] < j.eye[2] - 19 || std::fabs(s.water_height[i] - j.eye[1]) > 25)
            continue;
        std::memcpy(j.water_box[water], w, sizeof j.water_box[water]);
        j.water_height[water++] = s.water_height[i];
    }
    j.counts[0] = water;
    j.counts[1] = in.cells && (parts & WeatherRipples) ? uint32_t(kSplashes * rain) : 0u;
    // Leaves and dust (only by the rain map: what stands upwind, and the ground's height). Dust is a pale earth in the
    // light there, partly the air's own colour.
    const float leaves = in.cells ? held(s.weather[24], 0.f, 1.f) : 0.f, blown = in.cells ? held(s.weather[25], 0.f, 1.f) : 0.f;
    j.blown[0] = leaves, j.blown[1] = blown, j.blown[2] = std::floor(kLeavesNear * leaves);
    const float drift = in.cells ? held(s.weather[26], 0.f, 1.f) : 0.f;
    j.blown[3] = drift;
    const float earth[3] = {0.78f, 0.71f, 0.60f}, lit = brightness(j.sky) * 1.1f + brightness(j.sun) * 0.8f + 0.02f;   // (by half in the light's own colour)
    for (int k = 0; k < 3; ++k) j.dust[k] = held(0.75f * earth[k] * (0.4f * lit + 0.6f * (j.sky[k] * 1.1f + j.sun[k] * 0.8f + 0.02f)) * 1.75f + 0.25f * j.haze[k], 0.f, 1.f);
    const UINT64 at = in.ring * kRingBytes, bolt_at = at + kJob + 256;
    std::memcpy(mapped_ + at, &j, sizeof j);
    const bool strike = bolt_light > 0.f && seed && !pieces_.empty();
    if (strike) {
        std::vector<Piece> sized = pieces_;   // (its width in this result's pixels)
        for (Piece &q : sized) q.width *= height / 1080.f * 1.9f;
        std::memcpy(mapped_ + bolt_at, sized.data(), sized.size() * sizeof(Piece));
    }

    const UINT view_size = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT target_size = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = views_->GetCPUDescriptorHandleForHeapStart(), target = targets_->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = views_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(in.ring) * 2 * view_size, gpu.ptr += UINT64(in.ring) * 2 * view_size, target.ptr += SIZE_T(in.ring) * target_size;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(in.depth, &sv, cpu);
    sv.Format = DXGI_FORMAT_R32G32_UINT;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    sv.Texture2DArray = {0, 1, 0, 1, 0, 0.f};
    cpu.ptr += view_size;
    dev_->CreateShaderResourceView(in.surface, &sv, cpu);   // (none: it reads zeros)
    dev_->CreateRenderTargetView(in.result, nullptr, target);

    constexpr D3D12_RESOURCE_STATES compute = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, every = compute | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER b[4] = {change(in.result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RENDER_TARGET),
                                   change(in.depth, compute, every)};
    UINT barriers = 2;
    if (in.cells) b[barriers++] = change(in.cells, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, every);
    if (in.surface) b[barriers++] = change(in.surface, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    list->ResourceBarrier(barriers, b);
    ID3D12DescriptorHeap *heaps[] = {views_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(root_.Get());
    const D3D12_GPU_VIRTUAL_ADDRESS base = buffer_->GetGPUVirtualAddress();
    list->SetGraphicsRootConstantBufferView(0, base + at);
    list->SetGraphicsRootConstantBufferView(1, in.lamps ? in.lamps : base + rings_ * kRingBytes);
    list->SetGraphicsRootShaderResourceView(2, (in.cells ? in.cells : no_cells_.Get())->GetGPUVirtualAddress());   // (a root view has no bounds of its own: no map, as many zeros)
    list->SetGraphicsRootShaderResourceView(3, base + bolt_at);
    list->SetGraphicsRootDescriptorTable(4, gpu);
    const D3D12_VIEWPORT viewport{0, 0, width, height, 0, 1};
    const D3D12_RECT all{0, 0, LONG(result.Width), LONG(result.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &all);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const auto go = [&](const ComPtr<ID3D12PipelineState> &program, UINT corners, UINT count) {
        list->SetPipelineState(program.Get());
        list->DrawInstanced(corners, count, 0, 0);
    };
    if (j.flash[0] > 0.002f) go(flash_, 3, 1), go(glow_, 3, 1);
    if (strike) go(bolt_, 4, UINT(pieces_.size()));
    if ((parts & WeatherVeil) && (rain > 0.f || snow > 0.f)) go(veil_, 3, 1);
    if (blown > 0.f || drift > 0.f) go(dust_, 3, 1);
    if (j.counts[1]) go(splash_, 4, j.counts[1]);
    if (rain > 0.f) go(rain_, 4, UINT(j.rain[3]) + UINT(kRainFar * rain));
    if (snow > 0.f) go(snow_, 4, UINT(j.snow[3]) + UINT(kSnowFar * snow));
    if (leaves > 0.f) go(leaf_, 4, UINT(j.blown[2]) + UINT(kLeavesFar * leaves));
    for (UINT i = 0; i < barriers; ++i)
        std::swap(b[i].Transition.StateBefore, b[i].Transition.StateAfter);
    list->ResourceBarrier(barriers, b);
    why_ = in.cells ? "drawn" : "drawn without the rain map (no shelter, no splashes)";
    return true;
}
}
