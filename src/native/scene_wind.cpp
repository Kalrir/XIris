#include "scene_wind.hpp"
#include "weather_state.hpp"   // (local zonecull weather: weather_sway)
#include "scene_registry.hpp"
#include "game.hpp"
#include "guarded_read.hpp"
#include "pipeline.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <cstring>

namespace xi12::native {
namespace {
using WindUpdate = void(__thiscall *)(uintptr_t, uintptr_t);
struct WindState { uint32_t timer, phase, curve; };
static_assert(sizeof(WindState) == 12);
}

SceneWind *SceneWind::active_ = nullptr;
uintptr_t SceneWind::stock_wind_ = 0;
uintptr_t SceneWind::stock_wind_seed_ = 0;
thread_local int SceneWind::seed_override_ = -1;

bool SceneWind::start(Renderer &renderer, const WorldCasterLayout &layout) {
    if (active_ && active_ != this) return false;
    if (!active_) {
        renderer_ = &renderer; layout_ = layout;
        const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
        if (!discover_wind_caster_layout(text, layout_.cutout, wind_)) {
            log("native: scene wind unavailable (unverified wind placement update)");
            return false;
        }
        stock_wind_ = wind_.update;
        active_ = this;
        for (const auto call : wind_.calls) {
            const uint32_t relative = uint32_t(reinterpret_cast<uintptr_t>(&wind_at_draw) - call - 5);
            if (!game::write_code(call + 1, &relative, sizeof relative)) {
                stop();
                log("native: scene wind unavailable (draw hook)");
                return false;
            }
        }
    }
    if (!initialize_) {
        stock_wind_seed_ = wind_.seed;
        const uint32_t relative = uint32_t(reinterpret_cast<uintptr_t>(&wind_seed) - wind_.seed_call - 5);
        initialize_ = wind_.seed && game::write_code(wind_.seed_call + 1, &relative, sizeof relative);
        if (!initialize_)
            log("native: scene wind initialization of undrawn pieces unavailable (seed hook)");
    }
    grouping_ = initialize_; // the wind group (the fix behind the former switch native.scene_wind_group)
    log("native: scene wind enabled for %s pieces (ordinary scene)", initialize_ ? "loaded" : "initialized");
    return true;
}

void SceneWind::stop() {
    if (active_ != this)
        return;
    for (const auto call : wind_.calls) {
        const uint32_t hooked = uint32_t(reinterpret_cast<uintptr_t>(&wind_at_draw) - call - 5);
        if (rd<uint32_t>(call + 1) != hooked)
            continue;
        const uint32_t relative = uint32_t(wind_.update - call - 5);
        game::write_code(call + 1, &relative, sizeof relative);
    }
    if (initialize_) {
        const uint32_t hooked = uint32_t(reinterpret_cast<uintptr_t>(&wind_seed) - wind_.seed_call - 5);
        if (rd<uint32_t>(wind_.seed_call + 1) == hooked) {
            const uint32_t relative = uint32_t(wind_.seed - wind_.seed_call - 5);
            game::write_code(wind_.seed_call + 1, &relative, sizeof relative);
        }
    }
    log_stats();
    active_ = nullptr;
}

int __cdecl SceneWind::wind_seed() {
    return seed_override_ >= 0 ? seed_override_ : reinterpret_cast<int(__cdecl *)()>(stock_wind_seed_)();
}

void __fastcall SceneWind::wind_at_draw(uintptr_t renderer, void *, uintptr_t placement) {
    auto *s = active_;
    if (s && s->frame_ == s->renderer_->frame && renderer == s->renderer_object_ &&
        std::binary_search(s->prepared_.begin(), s->prepared_.end(), placement)) {
        ++s->draw_skips_;
        return;
    }
    reinterpret_cast<WindUpdate>(stock_wind_)(renderer, placement);
}

bool SceneWind::advanced(uintptr_t asset, uintptr_t placement) const {
    if (active_ != this) return false;
    return !rd<uint32_t>(asset + wind_.asset_wind) ||
        (frame_ == renderer_->frame && std::binary_search(prepared_.begin(), prepared_.end(), placement));
}

void SceneWind::prepare_scene(const ZoneLight &light) {
    if (active_ != this || !light.player) return;
    const auto pools = world_caster_pools(light.renderer, layout_);
    if (!scene_listed_ || scene_pools_ != pools) {
        scene_listed_ = true; scene_pools_ = pools; scene_placements_.clear();
        prepared_.clear(); members_.clear(); groups_.clear(); frame_ = UINT64_MAX;
        for (const auto &pool : pools) for (unsigned i = 0; i < pool.count; ++i) {
            const auto p = pool.placements + uintptr_t(i) * layout_.placement_step;
            if (rd<int16_t>(p + layout_.placement_alpha_mode) == 1) scene_placements_.push_back(p);
        }
    }
    prepare(light.renderer, scene_placements_);
}

void SceneWind::prepare(uintptr_t renderer, const std::vector<uintptr_t> &placements) {
    if (frame_ == renderer_->frame && renderer_object_ == renderer)
        return;   // once per frame, whoever asks first
    if (hold_ && !prepared_.empty() && frame_ + 1 == renderer_->frame && renderer_object_ == renderer) {
        frame_ = renderer_->frame;   // held (the true picture): the pieces stay prepared, none advances
        return;
    }
    const bool reuse = grouping_ && !groups_.empty() && frame_ + 1 == renderer_->frame && renderer_object_ == renderer;
    frame_ = renderer_->frame;
    renderer_object_ = renderer;
    if (reuse) {
        advance_groups(renderer);
    } else {
        prepared_.clear();
        groups_.clear();
        places_.clear();
        const auto update = reinterpret_cast<WindUpdate>(wind_.update);
        for (const auto placement : placements) {
            const bool initialized = rd<uint16_t>(placement + wind_.initialized) != 0;
            if (rd<uint8_t>(placement + layout_.placement_active) <= 1 || (!initialized && !initialize_))
                continue;
            const auto asset = rd<uintptr_t>(placement + layout_.placement_lod);
            if (!asset || rd<uint32_t>(asset + layout_.cutout.asset_kind) != 2 || !rd<uint32_t>(asset + wind_.asset_wind))
                continue;
            if (!initialized) {
                // The added off-camera initializations never call rand().
                const auto world = rd<D3DMATRIX>(placement + layout_.placement_world);
                seed_override_ = int(fnv1a(&world, sizeof world) & 0x7fff);
                update(renderer, placement);
                seed_override_ = -1;
                ++initialized_;
            } else {
                update(renderer, placement);
            }
            prepared_.push_back(placement);
        }
        std::sort(prepared_.begin(), prepared_.end());
        calls_ += prepared_.size();
        if (grouping_)
            build_groups();
    }
    if (gusts_.ours > 0.f) blow();
    ++frames_;
    updates_ += prepared_.size();
}

void SceneWind::build_groups() {
    members_ = prepared_;
    const auto key = [&](uintptr_t placement) {
        const auto state = rd<WindState>(placement + wind_.state);
        return std::pair{state.timer, state.curve};
    };
    std::sort(members_.begin(), members_.end(), [&](auto a, auto b) { return key(a) < key(b); });
    for (size_t i = 0; i < members_.size(); ++i)
        if (!i || key(members_[i]) != key(members_[i - 1]))
            groups_.push_back(i);
    groups_.push_back(members_.size());
}

void SceneWind::advance_groups(uintptr_t renderer) {
    const auto update = reinterpret_cast<WindUpdate>(wind_.update);
    for (size_t group = 1; group < groups_.size(); ++group) {
        const auto first = groups_[group - 1];
        const auto leader = members_[first];
        update(renderer, leader);
        ++calls_;
        const auto state = rd<WindState>(leader + wind_.state);
        for (auto i = first + 1; i < groups_[group]; ++i) {
            const auto placement = members_[i];
            std::memcpy(reinterpret_cast<void *>(placement + wind_.state), &state, sizeof state);
        }
    }
}

// (local zonecull weather, step 3) The game's update has set each piece's sway for this frame (1 upright, 0 as far as it
// goes; its own curve keeps its time beside ours, so nothing jumps when the wind drops); the weather's wind goes over it.
void SceneWind::blow() {
    if (places_.size() != prepared_.size()) {
        places_.clear();
        for (const auto placement : prepared_) {
            const auto world = rd<D3DMATRIX>(placement + layout_.placement_world);
            places_.push_back({world._41, world._43, weather_moves::unit(weather_moves::mix(uint32_t(int32_t(world._41 * 16.f)) * 73856093u ^ uint32_t(int32_t(world._43 * 16.f)) * 19349663u))});
        }
    }
    for (size_t i = 0; i < prepared_.size(); ++i) {
        const Place &p = places_[i];
        const auto at = reinterpret_cast<float *>(prepared_[i] + wind_.state + offsetof(WindState, phase));
        const float still = 1.f - weather_sway(p.x, p.z, p.own, gusts_.moved, gusts_.clock, gusts_.bend);
        *at += (still - *at) * gusts_.ours;
    }
}

// Which of the zone's pieces are plants: cut-outs whose own picture is mostly leaves or grass by its material label.
void SceneWind::find_plants(SceneRegistry &scene, bool list) {
    constexpr uint8_t kLeaves = 9;   // (material_maps.cpp's kinds: Jugner Forest's trees and grass)
    plants_.clear();
    plants_leaning_ = 0;
    struct Seen { bool plant; unsigned pieces, kinds[13]; float tall, wide; };
    std::unordered_map<const SceneryAsset *, Seen> seen;
    for (auto &[key, o] : scene.objects) {
        o.lean[0] = o.lean[1] = 0.f;
        if (o.family != SceneFamily::Wind || o.moving || o.dynamic || !o.owned || o.alpha_mode != 1 || !o.world_bounds_ready || !o.world_bounds_any)
            continue;
        const SceneryAsset *asset = nullptr;
        for (const auto &l : o.lods) if (l && !l->empty && l->covered) asset = l.get();   // (the nearest level)
        if (!asset || asset->surfaces.empty() || asset->surfaces.front().poses.size() > 1) continue;   // (one the game sways: blow)
        const auto [at, fresh] = seen.try_emplace(asset);
        Seen &s = at->second;
        if (fresh) {
            size_t whole = 0;
            for (const auto &surface : asset->surfaces) {
                const uint8_t kind = surface.label.kind < 13 ? surface.label.kind : 0;
                s.kinds[kind] += unsigned(surface.indices.size() / 3);
                whole += surface.indices.size() / 3;
            }
            // (a flat, tall one hangs on a wall or stands behind the zone as a picture of a wood: it does not lean)
            const auto &m = asset->bounds;
            const float high = m.max.y - m.min.y, thin = (std::min)(m.max.x - m.min.x, m.max.z - m.min.z);
            s.plant = 2 * size_t(s.kinds[kLeaves]) > whole && !(high > 1.5f && thin < 0.2f * high) && !(high > 5.f && whole < 12);
            const auto &b = o.world_bounds;
            s.tall = b.max.y - b.min.y, s.wide = (std::max)(b.max.x - b.min.x, b.max.z - b.min.z);
        }
        ++s.pieces;
        const float tall = o.world_bounds.max.y - o.world_bounds.min.y;
        if (!s.plant || !(tall > 0.05f)) continue;
        plants_.push_back({&o, o.origin.x, o.origin.z, weather_moves::unit(weather_moves::mix(uint32_t(int32_t(o.origin.x * 16.f)) * 73856093u ^ uint32_t(int32_t(o.origin.z * 16.f)) * 19349663u)), tall, o.world_bounds.max.y});
    }
    if (!list) return;
    log("zonecull: %zu plants to lean in the wind, of %zu cut-out models", plants_.size(), seen.size());
    unsigned lines = 0;
    for (const auto &[asset, s] : seen) {
        if (++lines > 120) break;
        std::string kinds;
        for (unsigned k = 0; k < 13; ++k) if (s.kinds[k]) kinds += " " + std::to_string(k) + ":" + std::to_string(s.kinds[k]);
        log("zonecull: cut-out %-16s %s x%u, %.1f tall %.1f wide, triangles by kind%s", asset->name, s.plant ? "PLANT" : "-", s.pieces, s.tall, s.wide, kinds.c_str());
    }
}

void SceneWind::sway(SceneRegistry &scene, const DirectX::XMFLOAT3 &near_to, bool list) {
    if (hold_) return;   // (each keeps the lean it has)
    const uint64_t key[6]{uint64_t(uintptr_t(&scene)), scene.epoch, scene.next_generation, scene.retirements, scene.resets, uint64_t(scene.objects.size())};
    const bool same = !std::memcmp(key, plants_key_, sizeof key);
    if (!(gusts_.ours > 0.f)) {   // (a calm: none leans, and the list is made anew when the wind comes)
        if (same) for (const Plant &p : plants_) p.object->lean[0] = p.object->lean[1] = 0.f;
        plants_.clear();
        plants_frame_ = 0, plants_leaning_ = 0;
        std::memset(plants_key_, 0, sizeof plants_key_);
        return;
    }
    if (!same || renderer_->frame - plants_frame_ >= 600) {   // (labels and models still come in after a zone's start)
        const bool said = scene.epoch == plants_key_[1] && plants_frame_ != 0;
        std::memcpy(plants_key_, key, sizeof key);
        plants_frame_ = renderer_->frame;
        find_plants(scene, list && !said);
    }
    constexpr float kFull = 70.f, kFar = 110.f;
    plants_leaning_ = 0;
    near_x_ = near_to.x, near_z_ = near_to.z, nearest_ = 1e30f;
    for (const Plant &p : plants_) {
        const float dx = p.x - near_to.x, dz = p.z - near_to.z, d2 = dx * dx + dz * dz;
        SceneObject &o = *p.object;
        if (d2 < nearest_) nearest_ = d2;
        if (!(d2 < kFar * kFar)) { o.lean[0] = o.lean[1] = 0.f; continue; }
        const float d = std::sqrt(d2), share = d < kFull ? 1.f : (kFar - d) / (kFar - kFull);
        const WeatherLean l = weather_lean(p.x, p.z, p.own, p.tall, gusts_.moved, gusts_.clock, gusts_.bend);
        const float by = gusts_.ours * share / p.tall;
        o.lean[0] = (l.along * gusts_.down[0] - l.across * gusts_.down[1]) * by;
        o.lean[1] = (l.along * gusts_.down[1] + l.across * gusts_.down[0]) * by;
        o.foot = p.foot;
        ++plants_leaning_;
    }
}

void SceneWind::log_sway() const {
    log("zonecull: %zu plants, %zu of them near enough to lean (from %.1f %.1f; the nearest %.1f away)", plants_.size(), plants_leaning_,
        near_x_, near_z_, plants_.empty() ? -1.f : std::sqrt(nearest_));
    unsigned poses[8]{}, most = 0;
    float least = 1.f, top = 0.f;
    for (const auto placement : prepared_) {
        const auto asset = rd<uintptr_t>(placement + layout_.placement_lod);
        const float steps = asset ? rd<float>(asset + layout_.cutout.asset_pose_count) : 0.f, phase = rd<WindState>(placement + wind_.state).phase ? rd<float>(placement + wind_.state + offsetof(WindState, phase)) : 0.f;
        const unsigned n = steps > 0.f && steps < 1000.f ? unsigned(steps) + 1 : 0;
        ++poses[n < 14 ? n / 2 : 7];
        most = n > most ? n : most;
        least = phase < least ? phase : least, top = phase > top ? phase : top;
    }
    log("zonecull: %zu of the zone's pieces sway (%zu cut-outs in all); poses 0-1: %u, 2-3: %u, 4-5: %u, 6-7: %u, 8-9: %u, 10-11: %u, 12-13: %u, more: %u (most %u); phase now %.2f to %.2f",
        prepared_.size(), scene_placements_.size(), poses[0], poses[1], poses[2], poses[3], poses[4], poses[5], poses[6], poses[7], most, least, top);
}

void SceneWind::log_stats() const {
    if (!wind_.update) return;
    log("native: scene wind frames=%llu updates=%llu draw_updates_skipped=%llu initialized=%llu stock_calls=%llu",
        frames_, updates_, draw_skips_, initialized_, calls_);
}

} // namespace xi12::native
