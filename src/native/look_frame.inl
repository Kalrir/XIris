// the world picture at our size, the
// window image W the game's own copies draw from, and names drawn after the copy at the window's size, switched live
// through look_settings (the xi12look add-on). Included inside Device. Off (the default) is today's path: nothing here
// runs before the first Present that asks for it.
LookOptions look_{}, look_used_=look_effective(LookOptions{});   // look_used_: what the frame draws
LookPasses look_passes_;
bool look_hooks_tried_=false, look_copy_ready_=false, look_names_ready_=false;
const char *look_off_reason_=nullptr;           // why the choices are not in use (VR, a missing contract)
const char *look_unavailable_=nullptr;          // why the cut could not be installed
std::string look_state_;                        // what took effect, as key=value lines (the options window's)
uint64_t look_live_since_=0;                    // the frame a live control last changed (logged once it settles)
int moon_held_[2]{-1,-1};                       // the held moon as last asked for: its day and phase step
LONGLONG sun_run_last_=0;                       // the sped-up day: its last frame (QueryPerformanceCounter; 0: not running) ...
double sun_run_ticks_=0;                        // ... and how far it has come from the held hour, in the arc's ticks
float sun_run_dt_=0;                            // ... and its last frame's seconds (0: not running; look_shape_sun's swing)
const char *look_fallback_=nullptr;             // latched: the size went back to the game's, and why
Image *world_picture_=nullptr, *world_depth_=nullptr;   // learned from the game's final copy; cleared by look_forget
std::vector<Image *> world_group_;              // every image re-backed at our size at least once (Image::look_tracked)
Microsoft::WRL::ComPtr<IDirect3DTexture8> window_image_, names_layer_;
Image names_depth_;
// The world depth at the size the game believes, for the game's own pictures that share the world depth (its visibility
// checks): they keep their exact geometry at any size we draw. Refreshed when the world depth may have changed since.
Image proxy_depth_;
bool proxy_stale_=true;
// (local zonecull g1) the parts of the proxy depth made since it last went stale (all of it: zc_proxy_whole_)
std::vector<D3D12_RECT> zc_proxy_rects_; bool zc_proxy_whole_=false;
// A probe: what made the copy stale before each refresh (0 a reset, 1 a game draw
// with the world depth bound, 2 our bodies' and effects' own target, 3 a clear, 4 our scenery), and stale copies not made.
uint32_t proxy_why_=0;
uint64_t look_proxy_by_[5]{}, look_proxy_skipped_=0, look_proxy_boxed_=0;
SceneryTarget names_target_{};
bool final_copy_scope_=false, after_final_copy_=false, final_copy_seen_=false;
bool names_scope_=false, names_drawn_=false, names_failed_=false, window_image_ready_=false, look_depth_warned_=false;
bool flash_scope_=false;
uint64_t window_frame_=UINT64_MAX, window_repeat_frame_=UINT64_MAX;   // the frame W was last made in, and one that shows it again (helper_round_trip)
uint64_t flash_frame_=0;   // (the last frame the game's screen flash went into the names layer: its made frames move no names)
uint64_t look_final_copies_=0, look_menu_copies_=0, look_name_draws_=0, look_tinted_copies_=0, look_proxy_refreshes_=0;
static inline Device *look_device_=nullptr;
static inline uintptr_t look_copy_original_=0;
DistortionPatch look_copy_patch_{};

static float look_scale(UINT real, UINT believed) { return real && believed ? float(real)/float(believed) : 1.f; }
static LONG look_map(LONG x, UINT real, UINT believed, bool up) {   // a believed pixel coordinate on the real picture
    if (!real || real==believed || !believed) return x;
    const int64_t v=int64_t(x)*real;
    return LONG(up ? (v+believed-1)/believed : v/believed);
}

void look_track(Image *img) {
    if (!img->look_tracked) { img->look_tracked=true; world_group_.push_back(img); }
}
void look_forget(Image *img) {
    img->look_tracked=false;
    world_group_.erase(std::remove(world_group_.begin(),world_group_.end(),img),world_group_.end());
    if (world_picture_==img) { world_picture_=nullptr; ui_surface_={}; }
    if (world_depth_==img) world_depth_=nullptr;
}
// Re-back one image (see Image::reback) and drop every binding cache that could still name its old resource.
bool look_reback(Image *img, UINT w, UINT h, bool as_float=false) {
    if (w==img->real_width() && h==img->real_height() && as_float==img->wide()) return true;
    if (img==backbuffer_->img || (auto_ds_ && img==auto_ds_->img) || !img->reback(this,w,h,as_float)) {
        log("native: look: picture %ux%u could not be drawn at %ux%u%s", img->width, img->height, w, h, as_float ? " in floats" : "");
        return false;
    }
    look_track(img);
    motion_fresh_="the world picture changed size";
    dirty_=DIRTY_ALL; memset(last_srvs_,0,sizeof last_srvs_);
    fade_targets_.clear(); glow_targets_.clear(); actor_refraction_targets_.clear();   // keyed by size
    screen_visibility_jump(r_.frame);   // no visibility answer from before the new size is served
    return true;
}
// The game's shared 256 x 256 picture, with a 256 x 256 depth of its own: heat haze, water shimmer and spells' distortion
// copy the world into it; ground circles are drawn into it from above and laid on the floor. Made for a 1 024 x 768
// screen, it is drawn here at that proportion of the view (copy_size), its depth with it, before a draw's targets are
// bound. The game keeps its own coordinates; the viewport maps them. game_picture_draw_: this draw goes into it.
Image *copy_unsized_=nullptr;   // one that could not be re-backed, left at the game's size
bool game_picture_draw_=false;
void look_size_game_picture() {
    bool into=false;
    if (!independent_view_target_ && rt_->container && !rt_->subresource()) {
        Image *to=rt_->img, *depth=ds_ ? ds_->img : nullptr;
        if (depth && (depth->width!=256 || depth->height!=256)) depth=nullptr;
        into=to->width==256 && to->height==256 && to->format==D3DFMT_A8R8G8B8 &&
            (depth || (world_picture_ && image_of(tex_[0])==world_picture_));
        // the view it serves: the world picture's real size, in the headset an eye's
        const UINT vw=world_picture_ ? world_picture_->real_width() : stereo_.mode ? stereo_.width : 0,
            vh=world_picture_ ? world_picture_->real_height() : stereo_.mode ? stereo_.height : 0;
        uint32_t w=256,h=256;
        if (vw && vh) copy_size(vw,vh,w,h);
        if (into && vw && to!=copy_unsized_ &&
            (w!=to->real_width() || h!=to->real_height() || (depth && (w!=depth->real_width() || h!=depth->real_height())))) {
            if (!to->reback(this,w,h) || (depth && !depth->reback(this,w,h))) copy_unsized_=to;
            dirty_=DIRTY_ALL; memset(last_srvs_,0,sizeof last_srvs_);
            log("native: look: the game's 256x256 picture drawn at %ux%u%s",to->real_width(),to->real_height(),depth?" with its depth":"");
        }
    }
    if (into!=game_picture_draw_) { game_picture_draw_=into; dirty_|=DIRTY_FFVS; }
    replay_took_=replay_take(into);   // (a spell's haze step: held, distort_replay.inl)
}
// A picture of the game's own size bound with the world depth while that depth is at our size (the visibility checks'
// scratch: full-screen quads that test the depth and never write it): it gets the world depth resampled to the size the
// game believes, so the game's checks see today's geometry. nullptr if the copy cannot be made (the depth is dropped).
// `tests`: the draw tests depth (else the copy's contents do not matter and a stale one is not made again).
Image *look_proxy_depth(bool tests) {
    Image &world=*world_depth_;
    if (proxy_depth_.width!=world.width || proxy_depth_.height!=world.height || proxy_depth_.format!=world.format || !proxy_depth_.res) {
        zc_proxy_rects_.clear(); zc_proxy_whole_=false;   // (local zonecull g1) a new copy holds no part yet
    }
    if ((proxy_depth_.width!=world.width || proxy_depth_.height!=world.height || proxy_depth_.format!=world.format || !proxy_depth_.res) &&
        (proxy_depth_.destroy(this), !proxy_depth_.create(this,world.width,world.height,1,1,D3DUSAGE_DEPTHSTENCIL,world.format,D3DPOOL_DEFAULT,false))) {
        look_fallback_="a copy of the scene depth could not be created at the game's resolution"; return nullptr;
    }
    if (format_info(world.format).dxgi!=DXGI_FORMAT_R24G8_TYPELESS || !look_passes_.ready()) {   // the depth pass's format
        look_fallback_="the scene depth format cannot be copied at the game's resolution"; return nullptr;
    }
    if (proxy_stale_ && !tests) ++look_proxy_skipped_;
    // (local zonecull g1) A screen-space draw from memory (the game's visibility checks: small quads into its 4096 x 4096
    // picture) gets only the part it covers made (its corners' extent, 2 pixels more each way), by the same pass with a
    // scissor: the pixels written are the same, the rest stay stale and are made before any later draw that covers them.
    // The whole copy at the game's 4096 x 4096 cost 0.17-0.33 ms of GPU time a frame. zc-proxy.off: whole, as before.
    if (tests) {
        if (proxy_stale_) { zc_proxy_rects_.clear(); zc_proxy_whole_=false; }
        D3D12_RECT need{}; bool part=false;
        if (!zc_proxy_off && zc_up_data_ && zc_up_stride_>=8 && zc_up_n_ && !(vs_&0x80000000) && (vs_&D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW) {
            float x0=1e30f,y0=1e30f,x1=-1e30f,y1=-1e30f;
            for (UINT v=0;v<zc_up_n_;++v) {
                const float *p=reinterpret_cast<const float *>(zc_up_data_+SIZE_T(v)*zc_up_stride_);
                x0=(std::min)(x0,p[0]); x1=(std::max)(x1,p[0]); y0=(std::min)(y0,p[1]); y1=(std::max)(y1,p[1]);
            }
            if (x0<=x1 && y0<=y1 && x0>-1e6f && y0>-1e6f && x1<1e6f && y1<1e6f) {
                need.left=LONG((std::max)(0.f,std::floor(x0)-2.f)); need.top=LONG((std::max)(0.f,std::floor(y0)-2.f));
                need.right=LONG((std::min)(float(world.width),std::ceil(x1)+2.f)); need.bottom=LONG((std::min)(float(world.height),std::ceil(y1)+2.f));
                part=need.left<need.right && need.top<need.bottom;
            }
        }
        bool covered=zc_proxy_whole_;
        if (!covered && part)
            for (const auto &k:zc_proxy_rects_)
                if (k.left<=need.left && k.top<=need.top && k.right>=need.right && k.bottom>=need.bottom) { covered=true; break; }
        if (!covered) {
            r_.transition(world.res,world.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            r_.transition(proxy_depth_.res,proxy_depth_.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
            look_passes_.depth(proxy_depth_.dsv_handle(this),world.width,world.height,r_.srv_cpu.at(world.srv),world.real_width(),world.real_height(),
                               part ? &need : nullptr);   // (upstream 1.0.19 does the same by the game's own test rectangle; this keeps
            // the parts already made and skips a test whose rectangle one of them covers)
            invalidate_owned_state();
            if (part) { zc_proxy_rects_.push_back(need); ++look_proxy_boxed_; } else zc_proxy_whole_=true;
            if (proxy_stale_) { ++look_proxy_refreshes_; ++look_proxy_by_[proxy_why_]; }
        }
        proxy_stale_=false;
    }
    return &proxy_depth_;
}

// ---- the cut: the game's final copy, and its copy into the menu picture -------------------------------------------
static void __fastcall look_copy(uintptr_t stream,void *,uintptr_t source,DWORD color,const void *from,const void *to) {
    auto *self=look_device_;
    const bool on=self && self->game_time_.draw_frame() && (self->look_used_.look || self->game_time_.render_limited());   // learn the world target even with effects off
    if (on) { self->flush_ui(); self->final_copy_scope_=true; }
    reinterpret_cast<void(__thiscall *)(uintptr_t,uintptr_t,DWORD,const void *,const void *)>(look_copy_original_)(stream,source,color,from,to);
    if (on) { self->flush_ui(); self->final_copy_scope_=false; self->after_final_copy_=true; }
}
void install_look_hooks() {
    look_hooks_tried_=true;
    if (stereo_.mode || stereo_.producer.configured()) return;   // the eye recipes own the same call sites
    const auto t=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    uintptr_t original=0;
    const auto site=screen_copy_site(t,original);
    if (!site) look_unavailable_="this client's final copy was not found";
    else if (!look_passes_.init(r_)) look_unavailable_="our copy passes could not be built (see the log)";
    else {
        look_copy_original_=original; look_copy_patch_.site=site; look_copy_patch_.size=5;
        memcpy(look_copy_patch_.saved.data(),reinterpret_cast<const void *>(site),5);
        const uint32_t relative=uint32_t(uintptr_t(&look_copy)-site-5);
        look_device_=this;
        look_copy_ready_=game::write_code(site+1,&relative,4);
        if (!look_copy_ready_) { look_copy_patch_={}; look_device_=nullptr; look_unavailable_="the final copy could not be patched"; }
    }
    if (look_copy_ready_) log("native: look: final copy found; our cut is ready");
    else log("native: look: %s; today's path retained",look_unavailable_);
    if (look_copy_ready_)
        look_names_ready_=vr_names_.init_scope(this,names_pass);
    if (look_names_ready_ && vr_names_.init_anchors(name_anchor) && (zc_snap_anchors_=true))   // (frame generation: each name's place; local zonecull n1: names told apart)
        log("native: look: the names' places found; made frames move each name with its own");
}
void remove_look_hooks() {
    if (look_copy_patch_.site) game::write_code(look_copy_patch_.site,look_copy_patch_.saved.data(),look_copy_patch_.size);
    look_copy_patch_={}; look_copy_original_=0; look_device_=nullptr; look_copy_ready_=false;
    log("native: look: final copies through W=%llu, menu copies through W=%llu, tinted final copies=%llu, name draws after=%llu,"
        " depth copies at the game's size=%llu (made stale by: a new frame %llu, the game's draws %llu, our bodies and effects %llu,"
        " clears %llu, our scenery %llu; not made, the draw not testing depth: %llu; only a visibility test's rectangle: %llu)",look_final_copies_,look_menu_copies_,look_tinted_copies_,
        look_name_draws_,look_proxy_refreshes_,look_proxy_by_[0],look_proxy_by_[1],look_proxy_by_[2],look_proxy_by_[3],look_proxy_by_[4],
        look_proxy_skipped_,look_proxy_boxed_);
}
// The game's full-window copy quad: pretransformed, one texture that is a picture of the game's, MODULATE2X, no depth, no blend.
bool look_copy_quad(D3DPRIMITIVETYPE type,UINT prims,UINT stride) const {
    const Image *src=image_of(tex_[0]);
    return type==D3DPT_TRIANGLESTRIP && prims==2 && stride==28 && vs_==(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1) && !ps_ &&
        src && src->rt && !rs_[D3DRS_ZENABLE] && !rs_[D3DRS_ZWRITEENABLE] && !rs_[D3DRS_ALPHABLENDENABLE] &&
        tss_[0][D3DTSS_COLOROP]==D3DTOP_MODULATE2X && tss_[1][D3DTSS_COLOROP]==D3DTOP_DISABLE;
}
// Called from DrawPrimitiveUP ahead of UI batching. Returns true when it drew the call itself.
bool look_copy_draw(D3DPRIMITIVETYPE type,UINT prims,const void *data,UINT stride,HRESULT &result) {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    if (!backbuffer_) return false;   // (a Reset that failed: no window to make the picture for)
    if (!(final_copy_scope_ || after_final_copy_) || !look_copy_quad(type,prims,stride)) return false;
    Image *src=image_of(tex_[0]);
    const DWORD diffuse=reinterpret_cast<const DWORD *>(static_cast<const uint8_t *>(data)+16)[0];
    bool through_w=false;
    if (final_copy_scope_ && !final_copy_seen_) {
        if (r_.frame_times) r_.frame_times->stamp_first(FrameTimes::StCut);   // (local zonecull w0)
        flush_ui();   // (a plugin's last names, before the layer is read)
        final_copy_seen_=true;
        if (independent_view_target_==&names_target_) { independent_view_target_=nullptr; dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON; }
        if (src!=world_picture_) {
            if (world_picture_) log("native: look: the world picture changed (%ux%u -> %ux%u)",world_picture_->width,world_picture_->height,src->width,src->height);
            ui_surface_={};
            world_picture_=src; world_depth_=nullptr; look_track(src); motion_fresh_="the world picture changed";
        }
        if ((diffuse&0xffffff)!=0x808080) ++look_tinted_copies_;
        if (look_used_.look && r_.frame_times) { flush_ui(); r_.gpu_mark(FrameTimes::CutBegin); }   // the cut's GPU work from here
        if (scenery_) scenery_->color.join();   // (local zonecull w2: the scenery worker's draws and motion records first)
        if (look_used_.look && world_depth_) motion_frame();   // the world picture is complete here
        helper_handed_=helper_between_shown_=helper_between_made_=framegen_cut_=false; framegen_count_=0;
        if (look_used_.look && look_used_.helper) helper_round_trip();   // out to the helper and back
        if (look_used_.look && (look_used_.resize || (look_used_.names_after && names_drawn_) || body_drawn_ || motion_view_srv_.ptr || look_used_.helper || look_used_.cel_outline>0.f || look_used_.cel_shade>0.f || rings_frame_==r_.frame ||
            picture_grade().any()))
            through_w=make_window_image();
        if (r_.frame_times) r_.frame_times->stamp(FrameTimes::StCutEnd);   // (local zonecull w0)
        if (through_w) ++look_final_copies_;
    } else if (after_final_copy_ && window_image_ready_ && src==world_picture_ && rt_->img!=backbuffer_->img &&
               !rt_->img->look_tracked && (diffuse>>24)==0) {
        through_w=true; ++look_menu_copies_;   // the menu picture's own copy of the world (its alpha stays 0)
    }
    if (!through_w) return false;
    flush_ui();
    IDirect3DBaseTexture8 *saved=tex_[0];
    tex_[0]=window_image_.Get(); dirty_|=DIRTY_TEX;
    framegen_copying_=true;   // (the copy itself: its layers are cleared to what it leaves, below)
    result=draw_up(type,prims,data,stride);
    framegen_copying_=false;
    tex_[0]=saved; dirty_|=DIRTY_TEX;
    if (final_copy_scope_) {   // (MODULATE2X: the HDR world goes to the screen times this, as the window image did)
        for (int k=0;k<3;++k) r_.hdr_tint[k]=2.f*float((diffuse>>(16-8*k))&255)/255.f;
        framegen_layers_begin(diffuse);
    }
    else framegen_menu_begin(diffuse);
    return true;
}
// Cel Shading's outlines and tones: the world's depth made readable for the window pass, when either is on and this frame
// has a depth of the format the pass reads. False: none of it this frame. `share`: a made frame's (frame generation), whose
// shapes are moved back toward the frame before along this frame's motion.
bool cel_inputs(LookPasses::Outline &o, float share=0.f) {
    if (!(look_used_.cel_outline>0.f || look_used_.cel_shade>0.f) || !world_depth_ || !world_depth_->res || format_info(world_depth_->format).dxgi!=DXGI_FORMAT_R24G8_TYPELESS) return false;
    r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);   // (the move pass is compute)
    o.depth=r_.srv_cpu.at(world_depth_->srv); o.depth_width=world_depth_->real_width(); o.depth_height=world_depth_->real_height();
    o.strength=look_used_.cel_outline; o.width=look_used_.cel_width;
    o.detail=look_used_.cel_detail; o.fade=look_used_.cel_fade;
    o.cel=look_used_.cel_shade; o.cel_bands=look_used_.cel_tones;
    o.has_kind=motion_kind_frame_==r_.frame && motion_.kind_picture(o.kind);   // which pixels are characters
    o.has_motion=o.has_kind && motion_.motion_picture(o.motion);   // (this frame's motion, made with the kinds)
    o.fresh=motion_fresh_now_; o.share=share; o.previous_picture=previous_picture_;
    const D3DMATRIX &p=motion_now_.projection;   // (this frame's camera, where it was captured: distances for the thinning)
    if (motion_now_.frame==r_.frame && motion_projection(p)) { o.depth_map[0]=p._43; o.depth_map[1]=p._34; o.depth_map[2]=p._33; }
    if (share>0.f) look_passes_.move_shapes(o);   // (failing that, the real frame's shapes)
    return true;
}
// Other programs' outlines this frame (actor_outlines.hpp): the rings' mask (the window's size) and the world depth, for
// the window pass. A
// made frame of frame generation takes its real frame's (shortcut: the rings stay where the real frame had them, half a
// frame behind a moving body; move them along the motion like Cel Shading's shapes if that shows).
bool ring_inputs(LookPasses::Ring &ring,UINT w,UINT h) {   // (w x h: the window pass's target)
    if (rings_frame_!=r_.frame || !world_depth_ || !world_depth_->res || format_info(world_depth_->format).dxgi!=DXGI_FORMAT_R24G8_TYPELESS ||
        !motion_.rings_pictures(ring.mask,ring.body,w,h)) return false;
    r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ring.depth=r_.srv_cpu.at(world_depth_->srv); ring.width=world_depth_->real_width(); ring.height=world_depth_->real_height();
    ring.pixels=ring_pixels_; ring.samples=float(ring_samples_);
    ring.jitter[0]=jitter_now_[0]; ring.jitter[1]=jitter_now_[1];
    return true;
}
// The player's own Brightness, Contrast, Color, Dark Areas and Warmth (none under a diagnostics view: look_effective).
LookPasses::Grade picture_grade() const { return {look_used_.picture_brightness,look_used_.picture_contrast,look_used_.picture_color,
    look_used_.picture_dark,look_used_.picture_warmth}; }
// W = the world picture at the bound target's size (the window), with the names layer over it. With the helper's
// result this frame, W is made from that instead (the world picture's size at Stage 4).
bool make_window_image() {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    const UINT w=rt_->width(), h=rt_->height();
    const Image *last=window_image_ ? &static_cast<Texture8 *>(window_image_.Get())->img : nullptr;
    const bool repeat=window_repeat_frame_==r_.frame && window_frame_==previous_picture_ && last && last->width==w && last->height==h;
    if (!world_picture_ || !world_picture_->res || !distortion_texture(window_image_,w,h,D3DFMT_A8R8G8B8)) return false;
    window_frame_=r_.frame;
    if (repeat) {   // (an HDR world's light beside it too)
        if (hdr_world_frame_==previous_picture_) hdr_world_frame_=r_.frame;
        return window_image_ready_=true;
    }
    Image &out=static_cast<Texture8 *>(window_image_.Get())->img;
    Image *layer=names_drawn_ && names_layer_ ? &static_cast<Texture8 *>(names_layer_.Get())->img : nullptr;
    flush_ui();
    r_.ensure_open();
    // Frame generation's check: the helper's made frame in its result's place (the same size and format).
    ID3D12Resource *helper_out=helper_between_shown_ ? helper_tex_.between.Get() : helper_tex_.result.Get();
    D3D12_RESOURCE_STATES &helper_out_state=helper_between_shown_ ? helper_between_state_ : helper_result_state_;
    if (helper_handed_) r_.transition(helper_out,helper_out_state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    else r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (layer) r_.transition(layer->res,layer->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    r_.transition(out.res,out.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE names=layer ? r_.srv_cpu.at(layer->srv) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    // A Stage 2 check view takes the world picture's place (same size); names stay over it.
    const D3D12_CPU_DESCRIPTOR_HANDLE world=motion_view_srv_.ptr ? motion_view_srv_
        : helper_handed_ ? r_.srv_cpu.at(helper_between_shown_ ? helper_between_srv_ : helper_result_srv_) : r_.srv_cpu.at(world_picture_->srv);
    const UINT source_w=helper_handed_ ? helper_result_[0] : world_picture_->real_width();
    const UINT source_h=helper_handed_ ? helper_result_[1] : world_picture_->real_height();
    LookPasses::Outline outline{};
    const bool outlined=!motion_view_srv_.ptr && cel_inputs(outline);
    LookPasses::Ring ring{};
    const bool ringed=!motion_view_srv_.ptr && ring_inputs(ring,w,h);
    D3D12_CPU_DESCRIPTOR_HANDLE body_view{};
    const D3D12_CPU_DESCRIPTOR_HANDLE *body=motion_view_srv_.ptr ? nullptr : body_layer_view(body_view);
    // An HDR world's light beside W (the helper's float result this frame, not a check view): to the screen at Present.
    const bool hdr=helper_handed_ && helper_hdr_ && !helper_between_shown_ && !motion_view_srv_.ptr;
    look_passes_.window(out.rtv_handle(this,0),w,h,world,source_w,source_h,layer ? &names : nullptr,look_used_.resize!=0,nullptr,
        motion_view_srv_.ptr ? 0.f : look_used_.sharpen,picture_grade(),nullptr,nullptr,outlined ? &outline : nullptr,body,hdr ? &hdr_world_ : nullptr,   // (not a check view)
        0.f,true,ringed ? &ring : nullptr);   // (a larger world picture: the sharp shrink in two passes)
    if (hdr) hdr_world_frame_=r_.frame;
    if (helper_handed_ && motion_stats_frame_==r_.frame) {   // a motion statistics frame: the finished picture too
        if (helper_between_shown_) motion_.forget_finished();   // (a made frame in its place: start again from the next)
        else motion_finished_measure(helper_out,helper_out_state,r_.srv_cpu.at(helper_result_srv_),helper_result_[0],helper_result_[1]);
    }
    if (r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::WindowEnd); }
    if (helper_handed_) r_.transition(helper_out,helper_out_state,D3D12_RESOURCE_STATE_COMMON);
    invalidate_owned_state();
    window_image_ready_=true;
    return true;
}

// ---- frame generation's names: each name's place and rectangle ----------------------------------------------------
// The names pass projects each name's place in the world before it draws its glyphs (VrNames::init_anchors); the glyphs'
// window rectangle is gathered as they go into the names layer. A made frame moves each name by its place's motion from the
// frame before to this one (framegen_moved_names). Last frame's places find this frame's again (the nearest within 2
// units: a walking character's name moves with it).
struct NameAnchor { float world[3]; float rect[4]; };
std::vector<NameAnchor> name_anchors_, name_anchors_before_;
std::vector<std::array<float,4>> plugin_names_;   // a plugin's nameplates this frame (look_plugin_names): each draw's rectangle
static void name_anchor(void *owner, const float *world, bool seen) {
    auto &d=*static_cast<Device *>(owner);
    if (!d.names_scope_ || !seen) return;
    ++d.zc_snap_seq_;   // (local zonecull n1: a new name; its draws share one offset)
    d.zc_snap_world_[0]=world[0]; d.zc_snap_world_[1]=world[1]; d.zc_snap_world_[2]=world[2];
    if (d.name_anchors_.size()>=LookPasses::MovedNames::kMost) return;
    d.name_anchors_.push_back({{world[0],world[1],world[2]},{FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX}});
}
// A draw into the names layer (pretransformed: its positions are the game's screen pixels): the last name's rectangle grows.
void look_name_bounds(const void *data, UINT stride, UINT first, UINT count) {
    if (flash_scope_ || weather_layer_scope_ || name_anchors_.empty() || !world_picture_ || !data || stride<8) return;
    if (!names_scope_) plugin_names_.push_back({FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX});   // (its name is found later: framegen_name_steps)
    float *r=names_scope_ ? name_anchors_.back().rect : plugin_names_.back().data();
    const float sx=look_scale(names_target_.width,world_picture_->width), sy=look_scale(names_target_.height,world_picture_->height);
    const uint8_t *v=static_cast<const uint8_t *>(data)+size_t(first)*stride;
    for (UINT i=0;i<count;++i,v+=stride) {
        const float *p=reinterpret_cast<const float *>(v);
        r[0]=(std::min)(r[0],p[0]*sx); r[1]=(std::min)(r[1],p[1]*sy); r[2]=(std::max)(r[2],p[0]*sx); r[3]=(std::max)(r[3],p[1]*sy);
    }
}

// ---- (local zonecull n1) names on whole pixels ----------------------------------------------------------------------
// The game puts a name's glyph quads at part-pixel places, and the glyphs are drawn smaller than the font picture's
// texels (Nameplate 22 px: 23 texel rows into 20 pixels), so each pixel blends texel rows; how sharp the strokes come out
// depends on where the rows fall on the pixel grid (measured, CPU-notes "Name sharpness"). Each name is moved by one
// offset (under a pixel, the same for all its draws, so its glyphs keep their spacing): its first quad's left edge onto a
// pixel edge and its first quad's middle row onto a pixel centre (zc_namesnap_frac: other fractions, for tests). A vertex
// at x lands at P = x * sx + 0.5 of the names layer's pixels (the screen-pixel mapping in pipeline.cpp with the names
// viewport, bind_targets). A name keeps last frame's whole pixel while its own place stays within 0.75 px of it, so a
// name drifting by part pixels does not flip between two pixels (hysteresis; zc-namesnap.nohyst: none). Draws into the
// names layer only (flat view; not the game's screen flash); a name = the draws after one name_anchor call (without the
// anchor hook: each draw on its own, no hysteresis). zc-namesnap.off: as before n1.
bool zc_snap_anchors_=false;   // (the name pass's projection hook is in: names told apart by name_anchor)
uint32_t zc_snap_seq_=0, zc_snap_seq_at_=UINT32_MAX;
uint64_t zc_snap_frame_=UINT64_MAX, zc_namelog_frame_=UINT64_MAX, zc_snap_draws_=0, zc_snap_names_=0, zc_snap_kept_=0;
unsigned zc_namelog_lines_=0, zc_namelog_left_=0;
float zc_snap_d_[2]{}, zc_snap_world_[3]{};
struct ZcSnapped { float world[3]; float at[2]; float to[2]; };   // a name's place, its own layer pixel (x left, y middle) and where it went
std::vector<ZcSnapped> zc_snapped_, zc_snapped_before_;
uint64_t zc_snapped_frame_=UINT64_MAX;
uint64_t zc_namefilter_draws_=0;   // (local zonecull n2: glyph draws read with the names filter, device.cpp)
uint64_t zc_glowlog_frame_=UINT64_MAX;   // (local zonecull glowdepth: the frame zc-glowlog.flag logs)
// (local zonecull n2) The draw-from-memory vertices being prepared (set round prepare), and the glyph's cell in its font
// picture (texels x0, y0, x1, y1, inclusive): the filter reads only inside it, as if each glyph were its own picture (the
// font picture packs its glyphs with 0-2 texels between them). One quad (two triangles, four vertices) a draw, else none.
struct ZcNfDraw { const uint8_t *data=nullptr; UINT stride=0, first=0, count=0; } zc_nf_;
float zc_cell_[4]{}, zc_cell_at_[4]{}; bool zc_cell_bound_=false;
bool zc_glyph_cell(UINT prims) {
    if (!zc_nf_.data || prims!=2 || zc_nf_.count!=4 || (vs_&0x80000000) || (vs_&D3DFVF_POSITION_MASK)!=D3DFVF_XYZRHW || !(vs_&D3DFVF_TEXCOUNT_MASK)) return false;
    UINT uv=16; if (vs_&D3DFVF_DIFFUSE) uv+=4; if (vs_&D3DFVF_SPECULAR) uv+=4;
    const Image *t=image_of(tex_[0]);
    if (!t || !t->width || !t->height || zc_nf_.stride<uv+8) return false;
    float lo[2]{FLT_MAX,FLT_MAX}, hi[2]{-FLT_MAX,-FLT_MAX};
    for (UINT i=0;i<4;++i) {
        const float *q=reinterpret_cast<const float *>(zc_nf_.data+size_t(zc_nf_.first+i)*zc_nf_.stride+uv);
        for (int a=0;a<2;++a) { lo[a]=(std::min)(lo[a],q[a]); hi[a]=(std::max)(hi[a],q[a]); }
    }
    const float size[2]{float(t->width),float(t->height)};
    for (int a=0;a<2;++a) {
        const float l=std::floor(lo[a]*size[a]+.5f), h=std::floor(hi[a]*size[a]+.5f)-1.f;
        if (!(l>=0.f && h>=l && h<size[a])) return false;   // (also a NaN)
        zc_cell_[a]=l; zc_cell_[a+2]=h;
    }
    return true;
}
// src: the game's vertices, dst: their copy in the upload ring (written only); first: the draw's first vertex, total:
// the vertices copied (from 0).
void zc_name_snap(const uint8_t *src, uint8_t *dst, UINT stride, UINT first, UINT total, char path, int type, UINT prims) {
    if (flash_scope_ || stereo_.mode || !world_picture_ || !src || !dst || stride<16 || first>=total ||
        (vs_&0x80000000) || (vs_&D3DFVF_POSITION_MASK)!=D3DFVF_XYZRHW) return;
    const float sx=look_scale(names_target_.width,world_picture_->width), sy=look_scale(names_target_.height,world_picture_->height);
    if (zc_snapped_frame_!=r_.frame) { zc_snapped_frame_=r_.frame; zc_snapped_before_.swap(zc_snapped_); zc_snapped_.clear(); }
    bool fresh=false;
    if (zc_snap_frame_!=r_.frame || !zc_snap_anchors_ || zc_snap_seq_at_!=zc_snap_seq_) {   // a new name: its offset
        fresh=true; zc_snap_frame_=r_.frame; zc_snap_seq_at_=zc_snap_seq_; ++zc_snap_names_;
        float lo=FLT_MAX, hi=-FLT_MAX;   // (the first quad's rows: its first four vertices, or the draw's)
        const UINT quad=(std::min)(total-first,4u);
        for (UINT k=0;k<quad;++k) { const float y=reinterpret_cast<const float *>(src+size_t(first+k)*stride)[1]; lo=(std::min)(lo,y); hi=(std::max)(hi,y); }
        const float *v0=reinterpret_cast<const float *>(src+size_t(first)*stride);
        float left=v0[0];
        for (UINT k=1;k<quad;++k) left=(std::min)(left,reinterpret_cast<const float *>(src+size_t(first+k)*stride)[0]);
        const float at[2]{left*sx+.5f,(lo+hi)*.5f*sy+.5f};
        float to[2];
        for (int a=0;a<2;++a) to[a]=std::floor(at[a]-zc_namesnap_frac[a]+.5f)+zc_namesnap_frac[a];
        if (zc_snap_anchors_ && zc_namesnap_nohyst<=0) {   // the same name last frame (its place within 2 units, its pixel within 3)
            const ZcSnapped *same=nullptr; float nearest=4.f;
            for (const ZcSnapped &b:zc_snapped_before_) {
                const float dx=b.world[0]-zc_snap_world_[0], dy=b.world[1]-zc_snap_world_[1], dz=b.world[2]-zc_snap_world_[2], d=dx*dx+dy*dy+dz*dz;
                if (d<nearest && std::fabs(b.at[0]-at[0])<3.f && std::fabs(b.at[1]-at[1])<3.f) { nearest=d; same=&b; }
            }
            if (same && std::fabs(same->to[0]-at[0])<.75f && std::fabs(same->to[1]-at[1])<.75f &&
                (same->to[0]!=to[0] || same->to[1]!=to[1])) { to[0]=same->to[0]; to[1]=same->to[1]; ++zc_snap_kept_; }
        }
        if (zc_snap_anchors_) zc_snapped_.push_back({{zc_snap_world_[0],zc_snap_world_[1],zc_snap_world_[2]},{at[0],at[1]},{to[0],to[1]}});
        zc_snap_d_[0]=(to[0]-at[0])/sx; zc_snap_d_[1]=(to[1]-at[1])/sy;
    }
    ++zc_snap_draws_;
    if (zc_fontdump_request) {   // (local zonecull n2 test aid: this glyph's font picture, as the game wrote it)
        zc_fontdump_request=0;
        if (const Image *t=image_of(tex_[0]); t && !t->shadow.empty() && !t->shadow[0].empty()) {
            const std::wstring path=dll_dir()+L"\\zc-font-"+std::to_wstring(t->width)+L"x"+std::to_wstring(t->height)+L"-fmt"+std::to_wstring(unsigned(t->format))+L".bin";
            const HANDLE f=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,0,nullptr);
            DWORD put=0;
            if (f!=INVALID_HANDLE_VALUE) { WriteFile(f,t->shadow[0].data(),DWORD(t->shadow[0].size()),&put,nullptr); CloseHandle(f); }
            log("zonecull: n2 font picture %ux%u format %u: %lu bytes written",t->width,t->height,unsigned(t->format),static_cast<unsigned long>(put));
        } else log("zonecull: n2 font picture: no CPU copy");
    }
    if (zc_namelog_request && zc_namelog_frame_!=r_.frame) {   // (test aids: zc-namelog.flag, one frame in full; .many: 240 frames, a line a name)
        zc_namelog_left_=zc_namelog_request>1 ? 240u : 1u; zc_namelog_request=0; zc_namelog_frame_=r_.frame; zc_namelog_lines_=0;
    }
    if (zc_namelog_left_ && zc_namelog_frame_!=r_.frame) { --zc_namelog_left_; zc_namelog_frame_=r_.frame; zc_namelog_lines_=0; }
    if (zc_namelog_left_>1 && fresh && zc_namelog_lines_<32) {
        ++zc_namelog_lines_;
        const float *v0=reinterpret_cast<const float *>(src+size_t(first)*stride);
        log("zonecull: n1 name at f=%llu name=%u world=%.2f,%.2f,%.2f v0=%.3f,%.3f d=%.3f,%.3f%s",static_cast<unsigned long long>(r_.frame),zc_snap_seq_,
            zc_snap_world_[0],zc_snap_world_[1],zc_snap_world_[2],v0[0]*sx,v0[1]*sy,zc_snap_d_[0]*sx,zc_snap_d_[1]*sy,zc_namesnap_off>0 ? " (off)" : "");
    }
    if (zc_namelog_left_==1 && zc_namelog_frame_==r_.frame && zc_namelog_lines_<96) {
        ++zc_namelog_lines_;
        UINT uv=16; if (vs_&D3DFVF_DIFFUSE) uv+=4; if (vs_&D3DFVF_SPECULAR) uv+=4;
        const bool has_uv=(vs_&D3DFVF_TEXCOUNT_MASK) && uv+8<=stride;
        const Image *t=image_of(tex_[0]);
        float box[4]{FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX};   // (the draw's extent in layer pixels, before the move)
        for (UINT k=first;k<total;++k) {
            const float *p=reinterpret_cast<const float *>(src+size_t(k)*stride);
            box[0]=(std::min)(box[0],p[0]*sx); box[1]=(std::min)(box[1],p[1]*sy); box[2]=(std::max)(box[2],p[0]*sx); box[3]=(std::max)(box[3],p[1]*sy);
        }
        char vs[8][72]{};
        for (UINT k=0;k<8 && first+k<total;++k) {
            const float *p=reinterpret_cast<const float *>(src+size_t(first+k)*stride);
            const float *q=reinterpret_cast<const float *>(src+size_t(first+k)*stride+uv);
            std::snprintf(vs[k],sizeof vs[k],"(%.3f,%.3f %.5f,%.5f)",p[0],p[1],has_uv ? q[0] : 0.f,has_uv ? q[1] : 0.f);
        }
        log("zonecull: n1 name draw f=%llu name=%u%s %c type=%d prims=%u verts=%u first=%u stride=%u fvf=0x%x tex=%ux%u mag=%u min=%u art=%u s=%.4f,%.4f d=%.3f,%.3f%s box=%.2f,%.2f,%.2f,%.2f %s %s %s %s %s %s %s %s",
            static_cast<unsigned long long>(r_.frame),zc_snap_seq_,zc_snap_anchors_ ? "" : "(no anchors)",path,type,prims,total-first,first,stride,unsigned(vs_),
            t ? t->width : 0u,t ? t->height : 0u,unsigned(tss_[0][D3DTSS_MAGFILTER]),unsigned(tss_[0][D3DTSS_MINFILTER]),unsigned(art_bound_),sx,sy,
            zc_snap_d_[0],zc_snap_d_[1],zc_namesnap_off>0 ? " (off)" : "",box[0],box[1],box[2],box[3],vs[0],vs[1],vs[2],vs[3],vs[4],vs[5],vs[6],vs[7]);
    }
    if (zc_summary_due(4))
        log("zonecull: n1 names: %llu draws of %llu into the names layer, %llu names, %llu kept last frame's pixel (snapping %s)",static_cast<unsigned long long>(zc_snap_draws_),
            static_cast<unsigned long long>(look_name_draws_),static_cast<unsigned long long>(zc_snap_names_),static_cast<unsigned long long>(zc_snap_kept_),zc_namesnap_off>0 ? "off" : "on");
    if (zc_summary_due(5))
        log("zonecull: n2 names filter %d: %llu glyph draws read with it",zc_namefilter_mode,static_cast<unsigned long long>(zc_namefilter_draws_));
    if (zc_namesnap_off>0) return;
    const float dx=zc_snap_d_[0], dy=zc_snap_d_[1];
    for (UINT i=0;i<total;++i) {
        const float *p=reinterpret_cast<const float *>(src+size_t(i)*stride);
        float *q=reinterpret_cast<float *>(dst+size_t(i)*stride);
        q[0]=p[0]+dx; q[1]=p[1]+dy;
    }
}

// ---- names after the copy -------------------------------------------------------------------------------------------
void look_names_scope(bool begin) {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    flush_ui();
    names_scope_=begin && look_used_.look && look_used_.names_after;
    if (!begin && independent_view_target_==&names_target_) {
        independent_view_target_=nullptr; dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON;
    }
}
// The game's screen flash (effect_flash_draw) adds its colour into the world picture before the final copy, so our light was
// cut into it (issue 227). In the flat view with the look on it goes into the names layer instead, over the finished light,
// added there as the game adds it (pipeline: panel 2).
void look_flash_scope(bool begin) {
    flush_ui();
    flash_scope_=begin && !stereo_.mode && look_used_.look && look_used_.names_after;
    if (!begin && independent_view_target_==&names_target_) {
        independent_view_target_=nullptr; dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON;
    }
}
// A plugin's own nameplates (HeadsUp): drawn into the world picture from inside the game's final copy, just before it, long
// after the game's name pass. Left there the upscaler took them for scenery: blurred, and shaking under FSR, as they do not
// carry the camera shift. The game itself draws nothing into the world picture there.
bool look_plugin_names() const { return final_copy_scope_ && !final_copy_seen_ && look_used_.names_after; }
// The names layer is no longer drawn into (the end of a scope that drew there).
void look_names_leave() {
    flush_ui();
    if (independent_view_target_==&names_target_) { independent_view_target_=nullptr; dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON; }
}
// (local zonecull wx25) A blend the names layer can hold: laid over by its alpha, or added (pipeline: panels 1 and 2).
bool look_layer_blend() const {
    if (!rs_[D3DRS_ALPHABLENDENABLE]) return true;
    const DWORD src=rs_[D3DRS_SRCBLEND],dst=rs_[D3DRS_DESTBLEND];
    return rs_[D3DRS_BLENDOP]==D3DBLENDOP_ADD && (src==D3DBLEND_SRCALPHA || src==D3DBLEND_ONE) && (dst==D3DBLEND_INVSRCALPHA || dst==D3DBLEND_ONE);
}
// In prepare, before bind_targets: a pretransformed name draw into the world picture goes to the names layer instead.
void look_route_names(const VertexDecl &decl) {
    if (weather_layer_scope_) {   // (local zonecull wx25: the game's own rain and snow, look_weather_layered)
        const bool fall=look_layer_blend() && rt_->img==world_picture_ && world_depth_ && ds_ && ds_->img==world_depth_;
        const bool first=fall && !names_drawn_;
        const bool into=fall && begin_names_layer();
        if (into && first) names_depth_early_=true;
        if (into!=(independent_view_target_==&names_target_)) {
            independent_view_target_=into ? &names_target_ : nullptr;
            dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON;
        }
        if (into && !weather_layer_said_) {
            weather_layer_said_=true;
            log("zonecull: weather: the game's own rain or snow goes over the finished light from frame %llu",static_cast<unsigned long long>(r_.frame));
        }
        return;
    }
    const bool divert=(names_scope_ || flash_scope_ || look_plugin_names()) && decl.rhw && rt_->img==world_picture_ && world_depth_ &&
        (flash_scope_ || (ds_ && ds_->img==world_depth_)) && begin_names_layer();
    if (divert && names_depth_early_) { fill_names_depth(); dirty_|=DIRTY_RT|DIRTY_VP; }   // (what the game drew since hides names too)
    if (divert!=(independent_view_target_==&names_target_)) {
        independent_view_target_=divert ? &names_target_ : nullptr;
        dirty_|=DIRTY_RT|DIRTY_VP|DIRTY_VSCOMMON;
    }
    if (divert) ++look_name_draws_;
    if (divert && flash_scope_) {
        if (!flash_frame_) log("native: look: the game's screen flash goes over the finished light");
        flash_frame_=r_.frame;
    }
}
// Once per frame, at the first name draw: the layer cleared, and the names depth filled from the world depth.
bool begin_names_layer() {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    if (!backbuffer_) return false;   // (a Reset that failed)
    if (names_drawn_) return true;
    if (names_failed_) return false;
    const UINT w=backbuffer_->width(), h=backbuffer_->height();
    if (!distortion_texture(names_layer_,w,h,D3DFMT_A8R8G8B8) ||
        ((names_depth_.width!=w || names_depth_.height!=h || !names_depth_.res) &&
         (names_depth_.destroy(this), !names_depth_.create(this,w,h,1,1,D3DUSAGE_DEPTHSTENCIL,D3DFMT_D24S8,D3DPOOL_DEFAULT,false)))) {
        names_failed_=true; log("native: look: names layer unavailable; names stay in the world picture"); return false;
    }
    Image &layer=static_cast<Texture8 *>(names_layer_.Get())->img;
    flush_ui();
    r_.ensure_open();
    r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear[4]{};
    r_.list->ClearRenderTargetView(layer.rtv_handle(this,0),clear,0,nullptr);
    fill_names_depth();
    names_target_.width=w; names_target_.height=h;
    names_target_.color=DXGI_FORMAT_B8G8R8A8_UNORM; names_target_.depth=DXGI_FORMAT_D24_UNORM_S8_UINT;
    names_target_.rtv=layer.rtv_handle(this,0); names_target_.dsv=names_depth_.dsv_handle(this);
    names_drawn_=true;
    return true;
}
bool names_depth_early_=false;   // the layer was opened by the weather, before the game drew all its depth
// The names depth from the world depth as it is now.
void fill_names_depth() {
    names_depth_early_=false;
    const UINT w=UINT(names_depth_.width), h=UINT(names_depth_.height);
    flush_ui();
    r_.ensure_open();
    if (world_depth_->real_width()==w && world_depth_->real_height()==h && world_depth_->format==D3DFMT_D24S8) {
        r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        r_.transition(names_depth_.res,names_depth_.state,D3D12_RESOURCE_STATE_COPY_DEST);
        r_.list->CopyResource(names_depth_.res,world_depth_->res);
    } else {
        r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        r_.transition(names_depth_.res,names_depth_.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        look_passes_.depth(names_depth_.dsv_handle(this),w,h,r_.srv_cpu.at(world_depth_->srv),world_depth_->real_width(),world_depth_->real_height());
        invalidate_owned_state();
    }
    r_.transition(names_depth_.res,names_depth_.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

// HDR output (screen_hdr.hpp): HDR10 while the setting asks and Windows shows HDR on the window's screen. The screen is
// looked at again when the window moves to another or Windows' displays change (checked twice a second at 60: cheap).
ScreenWatch screen_watch_;
ScreenHdr screen_hdr_{};
bool hdr_asked_=false;
uint64_t hdr_world_frame_=UINT64_MAX;   // the frame the window pass last wrote the HDR world
LookPasses::Picture hdr_world_;          // its picture (the window's size; 88 MB at 5120 x 2160)
bool hdr_refused_=false;   // a switch to HDR10 failed: not tried again until the screen or the setting changes
bool hdr_chosen() const { return look_.look && look_.hdr; }   // (XIris Graphics off: the game's own picture, SDR)
void hdr_frame() {
    if (r_.frame%30==1 && screen_watch_.changed(r_.hwnd)) {
        screen_hdr_=screen_watch_.now(r_.hwnd);
        hdr_refused_=false;
        log("native: HDR: the window's screen %s (its brightest %.0f nits, Windows' SDR content brightness %.0f nits)",
            !screen_hdr_.found ? "was not found" : screen_hdr_.on ? "shows HDR" : "shows SDR",screen_hdr_.peak,screen_hdr_.white);
    }
    if (hdr_chosen()!=hdr_asked_) { hdr_asked_=hdr_chosen(); hdr_refused_=false; }
    if (!r_.hdr || !helper_hdr_) {   // (no HDR world: its pictures go)
        look_passes_.drop(hdr_world_);
        framegen_worlds_drop();
    }
    r_.hdr_peak=look_.hdr_peak>0 ? look_.hdr_peak : screen_hdr_.peak>0 ? screen_hdr_.peak : 1000.f;
    // shortcut: Windows' SDR content brightness is read when the screen changes, not when its slider moves; re-read it if players ask.
    r_.hdr_white=look_.hdr_white>0 ? (std::max)(look_.hdr_white,80.f) : screen_hdr_.white>0 ? screen_hdr_.white : 203.f;
    const bool want=hdr_chosen() && screen_hdr_.on && !hdr_refused_;
    if (want==r_.hdr) return;
    if (presenter_.running()) {   // (frame generation starts again at the next Present, on the new buffers)
        log("native: frame generation paused for the screen's format after %llu frames shown, %llu of them made",
            static_cast<unsigned long long>(presenter_.shown()+presenter_.made_shown()),static_cast<unsigned long long>(presenter_.made_shown()));
        presenter_.stop();
    }
    hdr_refused_=!r_.set_hdr(want) && want;
}
const char *hdr_state() const {
    return r_.hdr ? "on" : !hdr_chosen() ? "off" : !screen_hdr_.on ? "sdr screen" : "failed";
}
// An Invisible body's layer (Device::draw_actor_faded over the light): the window's size, cleared at the body's first
// draw of the frame; the window pass frosts the picture under it, then lays it over, under the names.
Microsoft::WRL::ComPtr<IDirect3DTexture8> body_layer_;
SceneryTarget body_target_{};
bool body_drawn_=false;
bool open_body_layer() {
    if (!backbuffer_) return false;   // (a Reset that failed)
    if (body_drawn_) return true;
    const UINT w=backbuffer_->width(), h=backbuffer_->height();
    if (!distortion_texture(body_layer_,w,h,D3DFMT_A8R8G8B8)) return false;
    Image &layer=static_cast<Texture8 *>(body_layer_.Get())->img;
    flush_ui();
    r_.ensure_open();
    r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear[4]{};
    r_.list->ClearRenderTargetView(layer.rtv_handle(this,0),clear,0,nullptr);
    body_target_.width=w; body_target_.height=h;
    body_target_.color=DXGI_FORMAT_B8G8R8A8_UNORM; body_target_.depth=DXGI_FORMAT_UNKNOWN;
    body_target_.rtv=layer.rtv_handle(this,0); body_target_.dsv={};
    body_drawn_=true;
    return true;
}
// This frame's body layer, ready to be read (nullptr: none).
const D3D12_CPU_DESCRIPTOR_HANDLE *body_layer_view(D3D12_CPU_DESCRIPTOR_HANDLE &view) {
    if (!body_drawn_ || !body_layer_) return nullptr;
    Image &layer=static_cast<Texture8 *>(body_layer_.Get())->img;
    r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    view=r_.srv_cpu.at(layer.srv);
    return &view;
}

// ---- once per frame, at Present ---------------------------------------------------------------------------------
void look_frame_end() {
    if (const LookOptions before=look_; look_settings_poll(look_)) {
        if (!look_same_picture(look_,before)) {
            if (look_fallback_) log("native: look: the choices changed; the earlier fallback (%s) is lifted",look_fallback_);
            look_fallback_=nullptr;
        }
        // A switch is logged at once; a live control being dragged (the sun's strength, a lamp's reach) once it
        // settles (look_live_since_ below), so a drag does not write a line a frame.
        if (!look_same_picture(look_,before) || look_.sun!=before.sun || (look_.sun && (look_.sun_own!=before.sun_own ||
            look_.sun_rock!=before.sun_rock || look_.sun_bounce!=before.sun_bounce || look_.sun_soft!=before.sun_soft || look_.lamps_own!=before.lamps_own)) || look_.sun_smooth!=before.sun_smooth || look_.vsync!=before.vsync || look_.hdr!=before.hdr ||
            look_.game_shadows!=before.game_shadows || look_.detail!=before.detail || look_.dlss!=before.dlss || look_.vr_dlss!=before.vr_dlss || look_.view!=before.view)
            { log("native: look: %s",look_describe(look_).c_str()); look_live_since_=0; }
        else if (!(look_==before)) look_live_since_=r_.frame;
        // The big test shift's count: armed by a new command, and by any poll that returns it while no count runs (a
        // command that arrived after the last run ended itself), so it never runs without an end.
        if (look_.jitter==JitterBig && (!jitter_big_left_ || before.jitter!=JitterBig || before.jitter_frames!=look_.jitter_frames))
            jitter_big_left_=look_.jitter_frames;
        if (look_.stats_serial!=before.stats_serial) motion_stats_request(look_.stats_frames);
    }
    if (look_live_since_ && r_.frame>=look_live_since_+30) {   // a live control has settled: its one log line
        look_live_since_=0;
        log("native: look: %s",look_describe(look_).c_str());
    }
    // Player settings outside the look, live: vsync from the next Present, the game's character shadows.
    // (In the headset the headset paces the frames: the mirror window waiting for the monitor would only hold the eyes back.)
    r_.sync_interval=look_.vsync && !stereo_.mode && !stereo_.producer.configured() ? 1 : 0;
    hdr_frame();
    // VR eyes configured: the look is drawn in the headset's eyes (look_eyes.inl), never through the flat cut (the eye
    // recipes own the game's final copy); the flat window's own parts (its size, the names after its copy) stay off.
    // The headset's own DLSS goes in before the rules that follow from DLSS (the helper and motion with it).
    const bool vr=stereo_.mode || stereo_.producer.configured();
    LookOptions chosen=look_;
    // Reuse Present's focus sample. The normal Look transition handles paired
    // colour/depth resizing, helper lifetime and invalidating motion history.
    const bool behind=window_place_==1 || window_place_==2;
    if (background_look_.choose(chosen,behind,!vr && !presenter_.running() &&
            !recording_ && !independent_view_target_ && !motion_stats_open_ && !game_time_.why()))
        log("native: background look %s (requested look %u, dlss %u)",
            background_look_.paused ? "paused" : "resumed",look_.look,look_.dlss);
    upscaler_watch();
    chosen.upscaler=upscaler_for(look_.upscaler);   // never automatic from here on: the one in use (look_helper.inl)
    chosen.framegen_by=framegen_maker_for(look_.framegen_by);   // (frame generation's maker, the same way)
    const unsigned features=r_.look_link.sun_features();
    if (features) chosen.sun_maps=(features & look::SunMaps) && (chosen.sun_maps || !(features & look::SunRays));
    look_always_on(chosen);
    if (vr && chosen.look) chosen.dlss=chosen.vr_dlss;
    // Path tracing's upscaling mode (flat), where path tracing will run with it: Quality with the Upscaling tab off (an ini).
    else if (const uint32_t traced=look_traced_dlss(chosen)) chosen.dlss=traced;
    // A card that cannot run the upscaler in use (DLSS there, or FSR without AMD's files): none, whatever the mode chosen
    // (else an upscaling mode drew the picture smaller and only stretched it back, and in the headset the eyes' step stayed shut).
    // The same for one that did not start, and for a helper that has stopped for good: the world at its full size, with our
    // light where the helper makes it. (Not while either is still starting, or every login changed the size twice.)
    const bool helper_gone=helper_given_up();
    upscaler_off_=helper_gone || upscaler_cannot(chosen.upscaler) ? chosen.dlss : uint32_t(DlssOff);
    if (upscaler_off_) chosen.dlss=DlssOff;
    // Hall of the Gods (zone 251): the game marks its hall as water 1.6 units over the floor and draws none there (a sheet
    // nobody sees at that height): our water put a mirror over the floor. Its marked water is left out.
    if (chosen.water && zone_rule(zone_here(environment_.zone_kind()).number).dry) chosen.water=0;
    LookOptions want=look_effective(chosen);
    // (local zonecull wx54) Where the ceilings' strips give their own light, the zone's fixed one is held down (glow_strips.hpp).
    if (want.lamps_own && want.bounce_ours && glow_strips_in(zone_here(environment_.zone_kind()).number).count) want.cave_light*=kStripFill, want.bounce_back*=kStripBack;
    // Spacewarp in the headset: the eyes' depth and motion are made in the helper's step (eyes_cut_look), so it keeps the
    // helper on (a plain copy where nothing else asks for it), with or without DLSS.
    if (vr && want.look && want.vr_spacewarp) { if (!want.helper) want.helper=HelperOn; want.motion=1; }
    // (A stopped helper only the upscaler wanted is still wanted: its new tries, and the panel's word that it stopped.)
    if (helper_gone && upscaler_off_ && want.look && !want.helper) want.helper=HelperOn;
    look_off_reason_=nullptr;
    if (want.look && vr) { want.world=0; want.names_after=0; }
    else if (!vr && (want.look || look_.render_fps || look_.render_background) && !look_hooks_tried_) install_look_hooks();
    if (want.look && !vr && !look_off_reason_ && !look_copy_ready_) look_off_reason_=look_unavailable_;
    if (look_off_reason_) { want.look=0; want=look_effective(want); }
    // Full detail (the game's code here at Present; our scenery's choice from the next frame on, the same frame as the game's).
    if ((want.detail!=0)!=detail_asked_) set_scenery_detail(want.detail!=0);
    if (scenery_) scenery_->registry.full_detail=want.detail!=0;
    if (!look_names_ready_ || names_failed_) want.names_after=0;
    // The size fallback: the world at the game's size, so an upscale mode becomes DLAA (its size is the world's).
    if (look_fallback_) { want.world=0; if (look_dlss_upscales(want.dlss)) want.dlss=DlssDlaa; }
    // The game's own round character shadows: as the game chooses them (native.legacy_shadows, /look gameshadows), but
    // off while our own ray-traced character shadows are drawn, so nobody has two. The helper's
    // sun able to trace is the test, not this frame's pass, so a frame without the pass does not flash the game's. (A
    // helper that stopped leaves its last word standing there: ours only while it runs.)
    {
        long sun=look::PartOff; unsigned code=0,casters=0,assets=0;
        r_.look_link.sun_status(sun,code,casters,assets);
        const bool ours=want.look && want.sun && sun==look::PartReady && r_.look_link.state()==LookLink::Ready;
        const bool game=look_.game_shadows && !ours;
        if (game!=legacy_shadows_asked_) set_legacy_shadows(game);
    }
    if (!look_same_picture(want,look_used_) || want.sun!=look_used_.sun || want.sun_own!=look_used_.sun_own ||
        want.sun_rock!=look_used_.sun_rock || want.detail!=look_used_.detail || want.sun_bounce!=look_used_.sun_bounce || want.sun_soft!=look_used_.sun_soft) {
        screen_visibility_log("at a look change");   // the phase before it, for on/off comparisons
        log("native: look: in use from frame %llu: look %u world %u resize %u names %u motion %u jitter %u mipbias %u helper %u dlss %u sun %u detail %u own %u rock %u bounce %u soft %u: %s%s%s",static_cast<unsigned long long>(r_.frame),
            want.look,want.world,want.resize,want.names_after,want.motion,want.jitter,want.mip_bias,want.helper,want.dlss,want.sun,want.detail,want.sun_own,want.sun_rock,want.sun_bounce,want.sun_soft,want.look ? look_describe(want).c_str() : "the game's picture",
            look_off_reason_ ? "; not available: " : "",look_off_reason_ ? look_off_reason_ : "");
    }
    // the smooth sun and moon, handed to the zone environment once per change of what the frame wants; its hook
    // applies it on a call near a game minute's start, logged here at the Present after (the recorder's frame number).
    if (environment_installed_) {
        if ((want.sun_smooth!=0)!=environment_.continuous_wanted()) {
            environment_.set_continuous_time(want.sun_smooth!=0);
            if (!environment_.continuous_unavailable())
                log("native: look: sun smooth wanted %s at frame %llu; it switches at the start of the next game minute",
                    want.sun_smooth ? "on" : "off",static_cast<unsigned long long>(r_.frame));
        }
        // the held time of day (a check, so the look's master switch leaves it: on and off compare at the same hour), in
        // the arc's ticks: 216000 a Vana'diel hour
        int staged=want.sun_stage||want.sun_run ? int(want.sun_hour*216000.f)%5184000 : -1;
        if (want.sun_run) {   // a whole day in sun_day_minutes from the hour, round and round; a new length goes on from here
            LARGE_INTEGER now,f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
            if (sun_run_last_) {
                sun_run_dt_=float(double(now.QuadPart-sun_run_last_)/double(f.QuadPart));
                sun_run_ticks_=fmod(sun_run_ticks_+sun_run_dt_*5184000.0/(60.0*want.sun_day_minutes),5184000.0);
            }
            sun_run_last_=now.QuadPart;
            staged=int((staged+llround(sun_run_ticks_))%5184000);
        } else { sun_run_last_=0; sun_run_ticks_=0; sun_run_dt_=0; }
        if (staged!=environment_.staged_wanted()) {
            const bool was=environment_.staged_wanted()>=0;   // (a new hour while held: the look's own line says it)
            environment_.set_staged_time(staged);
            if (staged<0) log("native: look: sun and moon back on the game's clock at frame %llu",static_cast<unsigned long long>(r_.frame));
            else if (const char *why=environment_.staged_unavailable()) { if (!was) log("native: look: held time of day unavailable (%s)",why); }
            else if (!was) log(want.sun_run ? "native: look: the day sped up from %02d:%02d, from frame %llu"
                                            : "native: look: sun and moon held at %02d:%02d from frame %llu",staged/216000,staged/3600%60,
                               static_cast<unsigned long long>(r_.frame));
        }
        // the held moon: its picture by the day and the phase's step (the twelve the game has, 7 days each; the 84th days' new on 4)
        const int moon_day=want.moon_stage ? int(want.moon_day) : -1;
        const int moon_step=want.moon_stage ? int((4.f+42.f*want.moon_lit)/7.f) : -1;
        if (moon_day!=moon_held_[0] || moon_step!=moon_held_[1]) { moon_held_[0]=moon_day; moon_held_[1]=moon_step; environment_.set_staged_moon(moon_day,moon_step); }
        bool smooth_on=false;
        if (environment_.take_continuous_switch(smooth_on))
            log("native: look: sun smooth %s in use from frame %llu (the start of a game minute)",smooth_on ? "on" : "off",
                static_cast<unsigned long long>(r_.frame-1));
    }
    motion_frame_end(want);
    look_used_=want;
    if (!want.look || !want.sun || sun_light_frame_!=previous_picture_) night_clear();   // (our light is off, or the last picture had none)
    // The world picture's real size: the game's, the window's, or a share of the window (a minimised window keeps it).
    // A picture that stopped being the world picture or its depth goes back to the game's size.
    for (Image *img:std::vector<Image *>(world_group_))
        if (img!=world_picture_ && img!=world_depth_) { if (img->res_w || img->wide()) look_reback(img,img->width,img->height); look_forget(img); }
    // A size change waits until the depth bound with the world picture is known, so both change together.
    if (world_picture_ && world_depth_ && backbuffer_->width()>=64 && backbuffer_->height()>=64) {
        UINT w=world_picture_->width,h=world_picture_->height;
        if (want.look && !vr && look_dlss_upscales(want.dlss)) {   // the mode's size, whatever the world setting says
            uint32_t mw=0,mh=0;
            look_dlss_render_size(want.dlss,backbuffer_->width(),backbuffer_->height(),mw,mh);
            w=mw; h=mh;
        } else if (want.look && want.world) {
            w=(std::max)(64u,UINT((uint64_t(backbuffer_->width())*want.world+50)/100));
            h=(std::max)(64u,UINT((uint64_t(backbuffer_->height())*want.world+50)/100));
        }
        const UINT dw=look_map(world_depth_->width,w,world_picture_->width,true),dh=look_map(world_depth_->height,h,world_picture_->height,true);
        // An HDR world (the helper's, as helper_frame_end makes it): the world picture in floats, so what the game's effects
        // add together past white is kept. Each draw is still capped at white (pipeline.cpp's stages), as on the game's cards.
        const bool wide=want.look && !vr && want.helper && r_.hdr && want.view!=ViewBetween && !look_fallback_ &&
            world_picture_->format==D3DFMT_A8R8G8B8;
        if (w!=world_picture_->real_width() || h!=world_picture_->real_height() || dw!=world_depth_->real_width() || dh!=world_depth_->real_height() ||
            wide!=world_picture_->wide()) {
            const UINT old_w=world_picture_->real_width(),old_h=world_picture_->real_height();
            const bool ok=look_reback(world_picture_,w,h,wide) && look_reback(world_depth_,dw,dh);
            if (!ok) {
                look_fallback_="the scene could not be rendered at the requested resolution";
                look_reback(world_picture_,world_picture_->width,world_picture_->height);
                look_reback(world_depth_,world_depth_->width,world_depth_->height);
            }
            log("native: look: world picture %ux%u%s, depth %ux%u (the game believes %ux%u), was %ux%u",world_picture_->real_width(),
                world_picture_->real_height(),world_picture_->wide() ? " in floats (an HDR world)" : "",world_depth_->real_width(),
                world_depth_->real_height(),world_picture_->width,world_picture_->height,old_w,old_h);
        }
    }
    helper_frame_end(want);   // the helper's start, checks and shared pictures, for this size
    // the next frame's camera shift and texture bias, for this size. The ones DLSS brings (look_effective) apply
    // only while DLSS runs for these pictures (otherwise the plain picture would only shimmer and grain), and then follow
    // DLSS's output size (NVIDIA's rule) instead of the window's. A check view takes the picture's place without DLSS.
    LookOptions shift=want;
    const uint64_t dlss_output=want.dlss && !want.view && !vr ? helper_dlss_output(want.dlss) : 0;
    if (want.dlss && !dlss_output) {
        if (!look_.jitter) shift.jitter=JitterOff;
        if (!look_.mip_bias) shift.mip_bias=0;
    }
    if (vr) { shift.jitter=JitterOff; shift.mip_bias=0; }   // (the flat window is not DLSS's picture in VR)
    look_shift_frame(shift,dlss_output);
    if (vr) eyes_shift_frame(want);   // the eyes' own (look_eyes.inl)
    if (r_.frame%8==0) {   // what took effect, for the options window (a few times a second is plenty)
        shown_rate();
        frame_cost_rate(want);
        const std::string state=look_values_state(want);
        if (state!=look_state_) {
            look_state_=state; look_settings_state(look_state_);
            // What this machine can do, in the log whenever it changes (a player's report then says it).
            std::string machine;
            for (const char *key:{"state_vr=","state_rt=","state_rt_why=","state_dlss_available=","state_dlss_why="}) {
                const size_t at=state.find(key);
                machine+=at==std::string::npos ? std::string() : state.substr(at,state.find('\n',at)-at)+" ";
            }
            if (machine!=look_machine_) { look_machine_=machine; log("native: look: this machine: %s",machine.c_str()); }
        }
    }
    final_copy_seen_=after_final_copy_=names_drawn_=body_drawn_=window_image_ready_=false;
    framegen_layers_live_=false; framegen_menu_=nullptr; framegen_layers_off_="the game's copy was not seen";
    name_anchors_before_.swap(name_anchors_); name_anchors_.clear(); plugin_names_.clear();
    helper_between_made_=false;   // (made at a frame's hand-off, shown at its Present: never carried to the next frame)
    motion_view_srv_={};
    if (game_time_.draw_frame()) { proxy_stale_=true; proxy_why_=0; }
}
// The pictures the device made for itself, dropped at Reset and at the teardown alike: one made later is added here.
// (Frame generation's have their own, framegen_pictures_drop.)
void device_pictures_drop() {
    window_image_.Reset(); names_layer_.Reset(); body_layer_.Reset(); names_depth_.destroy(this); invisible_depth_.destroy(this); proxy_depth_.destroy(this);
    fade_targets_.clear(); glow_targets_.clear(); actor_refraction_targets_.clear();
    for (auto &t:distortion_source_) t.Reset();
    for (auto &t:distortion_crop_) t.Reset();
    distortion_ready_=false; distortion_original_crop_=nullptr;
}
// Reset: the game recreates its pictures; ours follow the new window at the next use.
void look_reset() {
    ui_surface_={};
    for (Image *img:std::vector<Image *>(world_group_)) { img->reback(this,img->width,img->height); img->look_tracked=false; }
    world_group_.clear(); world_picture_=world_depth_=nullptr;
    if (look_fallback_) log("native: look: Reset; the earlier fallback (%s) is lifted",look_fallback_);
    look_fallback_=nullptr; look_depth_warned_=false;
    device_pictures_drop(); names_failed_=false; proxy_stale_=true; proxy_why_=0;
    final_copy_seen_=after_final_copy_=names_drawn_=body_drawn_=window_image_ready_=names_scope_=false;
    framegen_layers_live_=false; framegen_menu_=nullptr; name_anchors_.clear(); name_anchors_before_.clear(); plugin_names_.clear();
    if (independent_view_target_==&names_target_) independent_view_target_=nullptr;
    motion_reset();
    look_shift_reset();
    helper_drop();   // the next Present publishes a new generation to the same helper
}
