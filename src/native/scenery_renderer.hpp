#pragma once
#include "scene_registry.hpp"
#include "lamp_points.hpp"
#include "material_maps.hpp"
#include <cfloat>
#include <cstdio>
#include <functional>

namespace xi12::native {
struct MotionSink;
struct MotionDraw;
struct SceneryTarget {
    unsigned width=0,height=0;
    DXGI_FORMAT color=DXGI_FORMAT_UNKNOWN,depth=DXGI_FORMAT_UNKNOWN;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{},dsv{};
    unsigned view_id=0; // main, left, right
    // the main view's camera shift (pixels of this target, x right, y down) and world texture bias.
    // Zero for every other target (eyes, the names layer, debug views).
    float jitter[2]{};
    float mip_bias=0;
};
// The frame's camera shift and texture bias for a main-view draw into the world picture.
struct LookShift { float x=0,y=0,bias=0; };
// A world sampler's mip bias, added to the game's own and clamped to D3D12's range.
inline void add_mip_bias(D3D12_SAMPLER_DESC &s,float bias) {
    if(bias) s.MipLODBias=s.MipLODBias+bias<-16.f?-16.f:s.MipLODBias+bias>15.99f?15.99f:s.MipLODBias+bias;
}
// A world sampler made 16x anisotropic (look_settings.hpp's aniso) where the game samples through its mips; one without
// mips keeps the game's filter. The game's scenery shrinks its textures by the nearest texel (MINFILTER point, MIPFILTER
// linear: the log's "scenery sampler" line, Lower Jeuno and Rolanberry), which is what shimmers and blurs at a
// slant; anisotropic filtering replaces that too.
inline void add_aniso(D3D12_SAMPLER_DESC &s,bool on) {
    if(on && s.MaxLOD>s.MinLOD) s.Filter=D3D12_FILTER_ANISOTROPIC, s.MaxAnisotropy=16;
}
// Common color consumer. Cameras/overlays/observation are not part of this class.
class SceneryRenderer {
public:
    void init(Device &device, Renderer &renderer) { device_ = &device; r_ = &renderer; }
    void shutdown();
    bool render(const SceneRegistry &scene, Image &color, Image &depth, const DirectX::XMFLOAT4X4 &view_projection,
        const DirectX::XMFLOAT3 &eye, const ZoneLight *light, const DirectX::XMFLOAT4X4 &view, const LookShift &shift = {}, bool defer = false);
    // (local zonecull w2) render's `defer`: the caller allows the draw recording to run on the scenery worker (no sun, no
    // headset, the flat main view); render then returns the frame as drawn once its game-thread half is done, and the
    // recording is joined by join(): every submission does (Renderer::submit), the cut before its motion passes, Present.
    void join();
    // (local zonecull w2d) After the main view's render: the sun's, its shape's and bounce light's settings back to none
    // (sun_targets, sun_shape, bounce with null); with the draw recording out on the worker, which reads them, at its join.
    void end_main();
    bool render(const SceneRegistry &scene, const SceneryTarget &target, const DirectX::XMFLOAT4X4 &view_projection,
        const DirectX::XMFLOAT3 &eye, const ZoneLight *light, const DirectX::XMFLOAT4X4 &view);
    void material_state(const D3D12_SAMPLER_DESC (&samplers)[2]) { memcpy(samplers_,samplers,sizeof samplers_); }
    void fog_state(bool enabled) { fog_enabled_=enabled; }
    void fill_state(bool wireframe) { wireframe_=wireframe; }
    // A flat view that is not the game camera (detached inspection camera) takes the independent-view lamp inputs.
    void independent_view(bool enabled) { independent_view_=enabled; }
    unsigned last_surfaces() const { return last_surfaces_; }
    // set only around the main view's draw into the world picture. Pieces that can move (doors, levers, lifts,
    // ride-zone and rigid pieces, posed plants) keep what was shown; what moved since last frame is recorded.
    void motion(MotionSink *sink) { motion_=sink; }
    // the ray-traced sun: the next render also writes the sun term and our depth into these targets (the world
    // picture's size, already cleared); null for none. `cutouts`: trees and fences cast, so a cut-out's own pixels
    // are marked for the helper. Our own sun and moon light when
    // `targets[2]` (the surface picture) is given: our scenery that is not a cut-out is lit from its true face, and
    // cut-outs are marked; `sun_only`: its term is our light alone (the "sun only" view); `flat`: the rounded-rock mode;
    // `darkness`: the tuning tab's shadow darkness (look_move_light on each draw's light constants, -1 to 1).
    // `game_light` off: no light of the game's own on our scenery (our sun or moon, the light meters and our lamps light
    // it; a check, with our own light); `paint_out`: how much of the shade in its painted vertex colours is taken out
    // (0 none, 1 all; look_settings.hpp's paint_shade). `all`: our light on everything: a piece whose
    // own light is not the zone's keeps it and adds our sun or moon, traced like the rest.
    // Round rock's cut softened, 0 to 1 (look_settings.hpp's rock_soft; set before sun_targets each frame).
    void rock_soft(float soft) { rock_soft_=soft; }
    // Darker nights: the factors on the zone's ambient and on its sun or moon (1: the game's), set with rock_soft.
    void night(float ambient,float moon,const float tint[3],const float sky[3]) { night_ambient_=ambient; night_moon_=moon; for(int i=0;i<3;++i) sun_tint_[i]=tint[i],sky_tint_[i]=sky[i]; }
    // Material maps (material_maps.hpp) on our own light's pieces, their tilt at `strength` (0: none; 1 as the pack made
    // it), from the pack in `dir` (opened at the first use), set with rock_soft. A bump piece takes them in place of the
    // game's own bump map where its texture has them. `check`: the check view, green where a texture has maps, red where
    // the pack has none for it (at any strength, 0 too).
    void material_maps(float strength,const std::wstring &dir,bool check,bool labels) {
        material_strength_=strength; material_check_=check; material_labels_=labels;
        if((strength>0 || check) && r_) materials_.open(*r_,dir);
    }
    std::string material_state() const { return material_strength_>0 || material_check_ ? materials_.state() : "off"; }
    // The finish grids (material_maps.cpp) for a character's draw, made ready now: nullptr without the labels (path
    // tracing's Reflections by Surface) or while they are not on the GPU.
    Image *material_grids();
    // The water's surfaces in reach of the main view's last selection (path tracing's water mirrors): each piece at its
    // height in the world with its box on the ground (min x, min z, max x, max z); pieces at one height that touch are
    // one.
    struct Water { float height, box[4]; };
    const std::vector<Water> &water() const { return water_; }
    // The game's water, a trial (look_settings.hpp's `water`), with our own light: the zone's water map on our scenery
    // (the game's paint kept under the water's level, each pixel's depth under it for path tracing's mirror).
    // `past_marks`: the zone's sea lies at 0 wherever nothing is marked too (Device's water_past_marks).
    void water_on(bool on,bool past_marks) { water_on_=on; water_past_marks_=past_marks; }
    // Where the game's fog ends for the piece our scenery last drew (its area's; units from the eye), for the air's
    // thickness; false before any piece, or when the game's fog was off for it.
    bool fog_range(float &end) const { end=fog_end_; return fog_seen_ok_; }
    // The game's fog colour of the last piece drawn (D3DCOLOR): the helper's true picture fogs toward it.
    DWORD fog_colour() const { return fog_colour_; }
    // The farthest-reaching fog of this frame's pieces: where it starts, ends and is whole, and its colour's bits (all 0:
    // none), for what water mirrors.
    const float *widest_fog() const { return widest_fog_; }
    // ... and the first three fog colours this frame's pieces drew with (0x00RRGGBB; unused: 0): a piece's own is told
    // to the helper by its place among them (the lamp surface, fog_marked), since each area has its own.
    void fog_table(uint32_t out[3]) const { for(unsigned i=0;i<3;++i) out[i]=i<fog_count_ ? fog_table_[i] : 0; }
    // 16x anisotropic filtering of the pieces' textures in the colour passes (look_settings.hpp's aniso; set with
    // material_state each frame).
    void aniso(bool on) { aniso_=on; }
    // Ambient Light (look_settings.hpp's ambient): the least flat light a piece gets, 0 none (set with aniso each frame).
    // Not where the game's light is made ours: bounce light's least light carries it there (look_helper.inl).
    void ambient_floor(float level) { ambient_floor_=level; }
    // (local zonecull wx56) Under the ceilings' light strips (glow_strips.hpp): kStripGlare and kStripPearl, 0 elsewhere.
    void strip_paint(float glare,float pearl) { strip_glare_=glare; strip_pearl_=pearl; }
    // `fixed`: the zone's light is not the sun or moon and is kept as the game draws it (sun_fixed_kept_): no piece takes it
    // as our sun (none receives it: nothing to trace), while the pieces still write the lamp surface.
    // `areas`: the zone's light is a fixed one under the game's own sky (Al'Taieu): every piece's own directional light is
    // that sun's share, so an area's own light (the sea floor's) keeps its colour and takes the zone's shadows.
    void sun_targets(const D3D12_CPU_DESCRIPTOR_HANDLE *targets,bool cutouts=false,bool sun_only=false,bool flat=false,float darkness=0,
                     bool game_light=true,float paint_out=0.f,bool all=false,bool fixed=false,float fixed_light=1.f,bool areas=false) {
        sun_fixed_=targets!=nullptr && fixed; sun_fixed_light_=sun_fixed_ ? fixed_light : 1.f; sun_areas_=targets!=nullptr && areas;
        sun_=targets!=nullptr; sun_cutouts_=sun_ && cutouts; sun_own_=sun_ && targets[2].ptr && own_vs_ && own_ps_;
        sun_only_=sun_own_ && sun_only; sun_flat_=sun_own_ && flat; sun_darkness_=sun_own_ ? darkness : 0.f;
        game_light_off_=sun_own_ && !game_light; paint_out_=sun_own_ && paint_out>0.f ? (paint_out<1.f ? paint_out : 1.f) : 0.f; sun_all_=sun_own_ && all;
        if(targets) { sun_rtv_[0]=targets[0]; sun_rtv_[1]=targets[1]; sun_rtv_[2]=targets[2]; sun_rtv_[3]=targets[3]; }
        // Lamps and torches as our own lights (targets[3], the lamp surface, with our own light): the pieces that write it
        // leave the game's lamp light out; the helper lights them by itself.
        sun_lamps_=sun_own_ && targets[3].ptr;
        if(!sun_lamps_) { lamp_points_=nullptr; sun_lamps_marked_=false; }
        sun_paint_=false;
    }
    // ... each pixel's own colour as layered (LookSunTargets::paint, after sun_targets): a sixth target with the lamp
    // surface; our own light's solid pieces write their own colour, its ground layers blend theirs over it by their alpha.
    void sun_paint(D3D12_CPU_DESCRIPTOR_HANDLE target) { sun_paint_=sun_lamps_ && target.ptr; if(sun_paint_) sun_paint_rtv_=target; }
    // ... the lamps the helper lights by this frame (their points, kept by the caller until render() returns): a piece
    // leaves only these out of the game's lamp light. `marked`: trees and fences (cut-outs) leave them out too.
    void sun_lamp_points(const LampPoints *points,bool marked) {
        lamp_points_=sun_lamps_ && points && !points->empty() ? points : nullptr; sun_lamps_marked_=sun_lamps_ && marked;
    }
    // With our own light, the zone's sun or moon as the next render shades with it: its colour times `fade`
    // (the horizon fade) and toward `ray` (world space, the direction the light travels; null: the game's own).
    void sun_shape(float fade,const float *ray) {
        sun_fade_=fade; sun_ray_set_=ray!=nullptr;
        if(ray) { sun_ray_[0]=ray[0]; sun_ray_[1]=ray[1]; sun_ray_[2]=ray[2]; }
    }
    // Bounce light: the next render lights our scenery from the helper's
    // light meters in place of the game's flat ambient, wherever they know the place; null for none. `pictures`: the
    // meters' light and reach (views; the caller keeps them readable by pixel shaders for the draw); `grid`: each grid's first cell and its meter spacing; `strength`: the meters' light
    // scaled; `floor`: the least light, as a share of the game's ambient; `alone`: the check view, the meters' light alone.
    struct Bounce {
        D3D12_CPU_DESCRIPTOR_HANDLE pictures[2]{};
        DirectX::XMFLOAT4 grid[5]{};   // (look::bounce_grids)
        DirectX::XMFLOAT4 middle{};   // the point the grids are centred on; w: cells up or down to each grid's middle
        float strength=1,floor=0;
        float least[3]{};   // the least light anywhere, a colour (min_light of the zone's ambient; 0: none)
        float least_sunlit=1;   // (local zonecull) ... its share the sun adds to (sun_less); the rest of it and the sun: the brighter
        bool alone=false;
        // Closed-in places (lamps_enclosed): the open sky's edge (bounce_closed; 0: off), how much of the game's light is
        // kept there (the indoor dial), the check view.
        float closed_edge=0,closed_light=1;
        float closed_view=0;
        // Closed-in places' steady light (look_steady): each colour's factor on the least light there; w the open sky's
        // edge (0: off).
        float steady[4]{};
        // Path tracing reads the relief's share of the meters' light from the lamp surface (scenery_renderer.cpp's
        // relief_marked).
        bool relief=false;
    };
    void bounce(const Bounce *b) { bounce_on_=b!=nullptr; if(b) bounce_=*b; }
    // The world box (x and z) round the scenery the main view and the eyes drew since the last take (empty: min > max):
    // bounce light lights as many grids as it reaches (look::bounce_grids_wanted).
    struct Reach { float min_x=FLT_MAX,min_z=FLT_MAX,max_x=-FLT_MAX,max_z=-FLT_MAX; };
    Reach take_drawn() { const Reach r=drawn_; drawn_={}; return r; }
    // What bounce() last set (VR: the frame's meters, kept for both eyes' draws).
    const Bounce *bounce_now() const { return bounce_on_ ? &bounce_ : nullptr; }
    // Our own sun light's shaders are ready (made with the rest at the first draw; false before it, or when they failed).
    bool own_ready() { return pipeline() && own_vs_ && own_ps_; }
    // ... and a cut-out can write the lamp surface (marked pixels may then take our own lamp light).
    bool cut_ready() const { return cut_ps_!=nullptr; }
    // The cut-out draws (trees, fences) that left lamps of ours out since the last call, and where the one nearest the
    // first lamp point (the lamp nearest the eye) stands.
    unsigned take_cut_lamps(DirectX::XMFLOAT3 &at) {
        const unsigned n=cut_lamp_draws_; at=cut_lamp_at_; cut_lamp_draws_=0; cut_lamp_nearest_=FLT_MAX; return n;
    }
    // The base map's sampler as a main-view draw of alpha mode 2 (clamp) or any other (wrap) samples it, with `mip_bias`.
    D3D12_SAMPLER_DESC base_sampler(bool clamp,float mip_bias,bool filtered=true) const;   // filtered: with aniso
    bool covers(const SceneRegistry &scene, const SceneObject &object) const;
    bool covers_eye(const SceneRegistry &scene, const SceneObject &object) const;
#ifdef XI12_SCENE_DEBUG
    void inspection_filter(unsigned filter) { inspection_filter_=filter; }
    // Game-only comparison view: the main view still chooses its pieces (so the game's covered draws stay suppressed),
    // but none is drawn.
    void select_main(const SceneRegistry &scene,const DirectX::XMFLOAT4X4 &view_projection,const DirectX::XMFLOAT3 &eye) {
        bool complete=true; last_surfaces_=unsigned(select(scene,view_projection,eye,0,complete).size());
    }
    void dump_views(FILE *file) const;
    const D3D12_SAMPLER_DESC &material_sampler(unsigned i) const {return samplers_[i];}
    void trace_draws(FILE *file) {trace_=file;}
#endif
private:
    struct SurfaceBuffer;
    // One surface to draw. The registry's piece keeps the asset alive for the frame; the buffer is resolved once
    // in select (no map lookup per draw).
    struct Draw { const SceneObject *object; const SceneryAsset *asset; const SurfaceBuffer *buffer; unsigned surface,pose; float distance;
                  uint8_t zc_hide=0;     // (local zonecull p2: render's occlusion answer, once per piece and model)
                  uint8_t blend=0;       // (local zonecull wx12: its surface's own, noted in select)
                  uint8_t glass=0;       // (local zonecull w2: the lamp glass bit, worked out on the game thread)
                  uint8_t fog=0;         // (local zonecull wx19: its fog colour's place in fog_table_, 0 none; fog_scan)
                  // (local zonecull w2d) its material maps (mat 1: map_views; 2: the pack has none, the check's red) and
                  // finish-grid tile, looked up on the game thread (they read the texture's picture, which the game may write
                  // anew while the worker records)
                  uint8_t mat=0; int16_t tile=0; D3D12_CPU_DESCRIPTOR_HANDLE map_views[2]{}; };
    // Valid until the next select: the scratch lists are kept between calls so a view costs no allocation.
    const std::vector<Draw> &select(const SceneRegistry &scene,const DirectX::XMFLOAT4X4 &view_projection,const DirectX::XMFLOAT3 &eye,unsigned view_id,bool &complete);
#ifdef XI12_SCENE_DEBUG
    unsigned inspection_filter_=0;
    struct ViewSample {uint64_t frame=UINT64_MAX,epoch=0; unsigned lods[3]{},surfaces=0; DirectX::XMFLOAT3 eye{}; DirectX::XMFLOAT4X4 clip{}; std::vector<uintptr_t> inherited,selected,outside;};
    std::array<ViewSample,3> views_{};
    FILE *trace_=nullptr;
#endif
    struct SurfaceBuffer {
        D3D12_VERTEX_BUFFER_VIEW attributes{};
        std::vector<D3D12_VERTEX_BUFFER_VIEW> positions;
        D3D12_INDEX_BUFFER_VIEW indices{};
        unsigned count = 0;
    };
    // A model's copy in graphics memory: one range of the renderer's buffer memory, per surface its vertices, the
    // positions of each pose and its indices.
    struct AssetBuffers {
        std::weak_ptr<SceneryAsset> owner;
        GpuRange memory;
        std::vector<SurfaceBuffer> surfaces;
    };
    Device *device_ = nullptr;
    Renderer *r_ = nullptr;
    MotionSink *motion_ = nullptr;
    void record_motion(MotionSink &m, std::vector<MotionDraw> &out, const SceneObject &o, const Draw &draw, const SurfaceBuffer &b, unsigned bias, D3D12_CPU_DESCRIPTOR_HANDLE texture);
    // (local zonecull w2) The pass in two halves: prepare_pass on the game thread (select, sort, cull, the maps' and the
    // textures' uploads and state changes, the sampler tables), record_pass the draw recording (rec: on the worker's own
    // list, ring and views; null: on the game thread's).
    struct PassState { bool complete=true,report=false,maps=false,grids=false,wet=false,seas=false,inside=false,prepassed=false,premapped=false;
                       unsigned missing_textures=0; D3D12_GPU_DESCRIPTOR_HANDLE samplers[2]{}; };
    bool prepare_pass(const SceneRegistry &scene,const SceneryTarget &target,const DirectX::XMFLOAT4X4 &vp,const DirectX::XMFLOAT3 &eye,const DirectX::XMFLOAT4X4 &view,PassState &p);
    bool record_pass(const SceneRegistry &scene,const SceneryTarget &target,const DirectX::XMFLOAT4X4 &vp,const DirectX::XMFLOAT3 &eye,const ZoneLight *light,const DirectX::XMFLOAT4X4 &view,const PassState &p,ZcRec *rec,unsigned part=0,size_t from=0,size_t to=SIZE_MAX);
    // (local zonecull wx19) What the pass notes of its pieces' fog, for every draw of sorted_ at once, ahead of
    // record_pass: the job's two parts then only read it.
    void fog_scan(const SceneRegistry &scene);
    struct Job { const SceneRegistry *scene=nullptr; SceneryTarget target{}; DirectX::XMFLOAT4X4 vp{},view{}; DirectX::XMFLOAT3 eye{};
                 ZoneLight light{}; bool has_light=false; PassState p{}; Image *depth=nullptr; D3D12_RESOURCE_STATES depth_state{};
                 bool cull=false; uint64_t epoch=0; bool begun=false,complete=false; double ms=0,a_ms=0;
                 // (local zonecull wx19) split: the draws from mid on are recorded by a second worker, into a list of its own
                 bool split=false,begun2=false,complete2=false; size_t mid=SIZE_MAX; LARGE_INTEGER t0{}; };
    Job job_;
    ZcRec rec_,rec2_;
    MotionSink *job_motion_=nullptr;
    std::vector<MotionDraw> *job_motion_draws_=nullptr,*job_motion_draws2_=nullptr;
    HANDLE job_thread_=nullptr,job_thread2_=nullptr;
    volatile LONG job_seq2_=0,job_left_=0;   // (wx19: the second worker's call; the parts still being recorded)
    // What both parts write: the pipelines made, the pieces' motion records, the cut-outs' lamps.
    std::shared_mutex pipelines_lock_; std::mutex motion_lock_,cut_lock_;
    // A part's last pipelines by key, so that most draws ask for theirs without the lock.
    struct PsoMemo { uint64_t key[32]{}; ID3D12PipelineState *pso[32]{}; };
    static DWORD WINAPI job_main2(void *self);
    void run_part(unsigned part);
    volatile LONG job_seq_=0,job_done_=0,job_quit_=0,job_left_out_=0,job_left_out2_=0;   // (left_out: that thread has ended, thread_end.hpp)
    bool job_out_=false,job_last_ok_=true;
    bool end_pending_=false;   // (local zonecull w2d: end_main's reset waits for the join)
    void end_now() { sun_targets(nullptr); sun_shape(1.f,nullptr); bounce(nullptr); }
    static DWORD WINAPI job_main(void *self);
    void run_job();
    bool post_job(const SceneRegistry &scene,const SceneryTarget &target,const DirectX::XMFLOAT4X4 &vp,const DirectX::XMFLOAT3 &eye,
                  const ZoneLight *light,const DirectX::XMFLOAT4X4 &view,const PassState &p,Image &depth,bool cull,double a_ms);
    void w2_log();
    // the w2 log line's counts (every 600 main-view passes)
    uint64_t w2_frames_=0,w2_worker_=0,w2_off_=0,w2_nodefer_=0,w2_report_=0,w2_incomplete_=0,w2_lastbad_=0,w2_other_=0,w2_bad_=0,w2_waited_=0,w2_sun_=0;
    double w2_job_ms_=0,w2_join_ms_=0,w2_a_ms_=0,w2_inline_b_ms_=0;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3DBlob> vs_, ps_,sun_ps_;
    Microsoft::WRL::ComPtr<ID3DBlob> own_vs_,own_ps_,layer_ps_;   // our own sun light's shaders (null: unavailable)
    Microsoft::WRL::ComPtr<ID3DBlob> cut_ps_;           // ... and a cut-out's, writing the lamp surface (null: cut-outs write none)
    bool sun_=false,sun_cutouts_=false;           // the next render writes the sun term and its depth (sun_targets)
    bool sun_own_=false,sun_only_=false,sun_flat_=false;   // ... lit by our own sun light (sun_targets)
    float rock_soft_=0;                                     // ... round rock's cut softened (rock_soft)
    MaterialMaps materials_; float material_strength_=0; bool material_check_=false, material_labels_=false;
    Image material_grids_;
    bool aniso_=false;                                      // 16x filtering in the colour passes (aniso)
    float night_ambient_=1,night_moon_=1;                   // darker nights (night)
    float ambient_floor_=0;                                 // Ambient Light's level (ambient_floor)
    float sun_tint_[3]{1,1,1};                              // the living sky's colour on the sun or moon (night)
    float sky_tint_[3]{1,1,1};                              // ... and on the ambient, the sky's own light (night)
    float fog_end_=0.f; bool fog_seen_ok_=false;             // where the last piece's fog ends (fog_range)
    std::vector<Water> water_;
    // The zone's water map as a texture (SceneRegistry::water_map, by its generation), with our own light and water_on.
    // A map of the zone's as a texture (our own water's, the game's sea sheets'), made anew when its generation changes.
    // `retry`: it could not be made for want of memory, and is tried again from this frame (UINT64_MAX: never).
    struct MapTexture { Microsoft::WRL::ComPtr<ID3D12Resource> res; UINT srv=UINT_MAX; uint64_t generation=UINT64_MAX,retry=UINT64_MAX; };
    bool water_on_=false,water_past_marks_=false; MapTexture water_tex_,sheets_tex_,inside_tex_;
    bool map_upload(MapTexture &t,uint64_t generation,int width,int height,DXGI_FORMAT format,const std::function<void(uint32_t *row,UINT y)> &fill);
    void map_release(MapTexture &t);
    void note_water(const DirectX::XMFLOAT4X4 &world,const ScenerySurface &surface);
    DWORD fog_colour_=0;                                    // the last piece's fog colour (fog_colour)
    float widest_fog_[4]{};                                 // (widest_fog; with the frame's fog colours)
    DWORD fog_table_[3]{}; unsigned fog_count_=0; uint64_t fog_frame_=UINT64_MAX;   // the frame's fog colours (fog_table)
    float sun_darkness_=0;                                  // ... with the tuning tab's shadow darkness
    float sun_fade_=1,sun_ray_[3]{}; bool sun_ray_set_=false;   // ... its colour's fade and its direction (sun_shape)
    bool game_light_off_=false;                             // ... and its check
    float strip_glare_=0.f,strip_pearl_=0.f;                 // (strip_paint)
    float paint_out_=0.f;                                   // ... the painted colours' shade taken out (0 none to 1 all)
    bool sun_all_=false;                                    // ... on everything: pieces lit by another light add ours
    bool bounce_on_=false;                                  // the next render reads the light meters (bounce)
    Bounce bounce_;
    Reach drawn_;
    unsigned bounce_parameter_=0;                           // their table's place in the root signature
    D3D12_CPU_DESCRIPTOR_HANDLE sun_rtv_[4]{};
    bool sun_lamps_=false;                                  // ... and the lamp surface as a fifth target (sun_targets)
    bool sun_paint_=false; D3D12_CPU_DESCRIPTOR_HANDLE sun_paint_rtv_{};   // ... and the layered own colour as a sixth (sun_paint)
    const LampPoints *lamp_points_=nullptr; bool sun_lamps_marked_=false;   // (sun_lamp_points)
    bool sun_fixed_=false;                                  // (sun_targets' `fixed`)
    float sun_fixed_light_=1.f;                             // ... and how much of that fixed light is kept (Cave Brightness)
    bool sun_areas_=false;                                  // (sun_targets' `areas`)
    unsigned cut_lamp_draws_=0; float cut_lamp_nearest_=FLT_MAX; DirectX::XMFLOAT3 cut_lamp_at_{};             // (take_cut_lamps)
    std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines_;
    std::unordered_map<const SceneryAsset *, AssetBuffers> assets_;
    uint64_t uploaded_epoch_ = UINT64_MAX;
    uint64_t uploaded_surface_version_ = UINT64_MAX;
    bool pipeline_attempted_ = false;
    D3D12_SAMPLER_DESC samplers_[2]{};
    bool fog_enabled_=false, independent_view_=false, wireframe_=false;
    unsigned last_surfaces_=0;
    bool pipeline();
    // ours: a draw lit by our own sun light (with it on: not a cut-out).
    ID3D12PipelineState *state(DXGI_FORMAT color, DXGI_FORMAT depth, const ScenerySurface &surface, bool reverse_cull, unsigned bias, bool rigid=false,bool ours=false,bool layer=false,PsoMemo *memo=nullptr);
    const AssetBuffers *upload(const std::shared_ptr<SceneryAsset> &asset);
    std::vector<Draw> draws_, blend_;
    std::vector<Draw> sorted_;   // (local zonecull change: render's draws grouped by asset surface)
};
}
