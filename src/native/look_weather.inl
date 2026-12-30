// (local zonecull weather, steps 1 and 2) The weather for the look: the game's weather id (ZoneEnvironment::weather_id, or
// zc-weather-force.txt's), the ground's soak and dry timers (weather_state.hpp) and what the helper's path tracer takes of
// them (Slot::weather: wet surfaces and puddles, look_bounce.hlsl's weather_look) and draws over the picture (rain, snow and
// lightning, look_weather.hpp), the game's own rain and snow hidden under ours; with zc-weather-log.flag, the weather's
// changes and, for 60 s after each change, the game's own weather effect elements (a 'weat' folder in their chain), once
// each, and how many screen flashes the game drew meanwhile (does thunder flash by itself?). Included in the device class.
WeatherState weather_{};
uint64_t weather_epoch_=UINT64_MAX,weather_note_tick_=0;
uint64_t weather_frame_=UINT64_MAX;   // the frame look_weather_frame last ran on (a frame of our light)
// Whether that was this picture or the last one (frames count game updates: with a drawing limit several pass between two).
bool weather_lately() const { return weather_frame_!=UINT64_MAX && drawn_lately(weather_frame_,r_.frame,previous_picture_); }
int64_t weather_qpc_=0;            // ... and when (the performance counter: GetTickCount64 steps by 16 ms, and what falls would judder)
int weather_said_=-2;              // the weather last logged (-2: none since the log was turned on)
int weather_used_=-1;              // the weather the look takes now (forced or the game's; -1: not known)
float weather_open_=1.f;           // 1 - cave_share_ (a cave's or an indoor zone's fixed light has no weather)
uint64_t weather_recon_until_=0;   // the recon's end (GetTickCount64; 0: off)
unsigned weather_recon_lines_=0;
uint32_t weather_recon_flashes_=0;
unsigned weather_recon_others_=0;
std::vector<uint64_t> weather_recon_seen_;
uint32_t weather_salt_=0;           // (each session its own patterns on characters: weather_roll.hpp)
float weather_dt_=0.f;             // seconds since the frame before (a stall: at most half of one)
int weather_kind_now_=0;           // what the element being drawn is of the game's weather (look_weather_hides: 1 rain, 2 snow, 3 lightning, 4 snow smoke)
bool weather_watch_=false;         // the game's weather elements are looked at in the effect dispatch (look_weather_hides)
bool weather_hid_said_=false,weather_dark_said_=false,weather_none_said_=false;   // (a log line once a spell of weather)
unsigned weather_drawn_=0;         // the helper's last word on it (LookLink::weather_drawn), and when it changed
uint64_t weather_drawn_tick_=0,weather_lit_tick_=0;   // (lit: the game's lightning pictures last drew)
std::unordered_map<uint64_t,uint8_t> weather_known_;   // generators told (weather_picture), by their place and name
// Each frame of our light (look_helper.inl, after the zone's light is read).
void look_weather_frame(uint64_t epoch) {
    if (weather_frame_==r_.frame && epoch==weather_epoch_) return;   // (once a frame)
    const uint64_t tick=GetTickCount64();
    LARGE_INTEGER now,rate;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&rate);
    const double passed=weather_qpc_ && rate.QuadPart>0 ? double(now.QuadPart-weather_qpc_)/double(rate.QuadPart) : 0.;
    const float dt=passed>0. ? float((std::min)(passed,0.5)) : 0.f;   // (a stall counts as half a second)
    weather_qpc_=now.QuadPart;
    if (weather_frame_!=UINT64_MAX && !weather_lately()) weather_.lightning.cut();   // (frames without the weather: no second rise)
    weather_frame_=r_.frame;
    uint32_t raw=0;
    const int game=environment_.weather_id(&raw);
    const int used=zc_weather_force>=0 ? zc_weather_force : game;
    const bool zoned=epoch!=weather_epoch_;
    if (zoned) {
        weather_epoch_=epoch; weather_.zone_in(); weather_known_.clear();
        weather_.lightning.seed(uint32_t(tick)^0x5BD1E995u);
    }
    weather_dt_=dt;
    const uint32_t begun=weather_.lightning.begun;
    weather_.step(dt,used,r_.look_link.weather_open()*weather_open_);   // (not known: no rain, the ground dries)
    if (zc_weather_log>0 && weather_.lightning.begun!=begun)
        log("zonecull: weather: our flash %u at frame %llu%s",weather_.lightning.begun,static_cast<unsigned long long>(r_.frame),weather_.lightning.bolt>0.f ? ", with a bolt" : "");
    if (!weather_salt_) weather_salt_=uint32_t(now.QuadPart)|1u;
    weather_rolls={environment_.local_id(),weather_mix(weather_salt_,weather_.body.turn),weather_mix(~weather_salt_,weather_.others.turn)};
    weather_used_=used;
    weather_open_=1.f-(cave_share_<0.f ? 0.f : cave_share_>1.f ? 1.f : cave_share_);
    // Whether the game's own weather is looked at: only while something falls or it storms (no cost in clear weather).
    const WeatherProfile falls=weather_profile(used),games=weather_profile(game);
    // (local zonecull wx25: with Weather Effects off too, for look_weather_layered)
    const bool watch=(falls.rain>0.f || falls.snow>0.f || falls.storm>0 || games.rain>0.f || games.snow>0.f || weather_.rain>0.f || weather_.snow>0.f);
    if (!watch && weather_watch_) weather_hid_said_=weather_dark_said_=weather_none_said_=false,weather_known_.clear();
    weather_watch_=watch;
    if (const unsigned drawn=r_.look_link.weather_drawn(); drawn!=weather_drawn_) weather_drawn_=drawn,weather_drawn_tick_=tick;
    if (!weather_drawn_) weather_drawn_tick_=0;
    if (zc_weather_log>0) {
        if (used!=weather_said_ || zoned) {
            log("zonecull: weather %d (%s)%s at frame %llu (the game's word %04X%s, id %d); ground wet %.2f, puddles %.2f, open %.2f%s",
                used,weather_name(used),zc_weather_force>=0 ? " FORCED" : "",static_cast<unsigned long long>(r_.frame),unsigned(raw),
                game<0 ? ": not read" : "",game,weather_.wet,weather_.puddle,weather_open_,zoned ? " (new zone)" : "");
            weather_said_=used; weather_note_tick_=tick;
            weather_recon_until_=tick+60000; weather_recon_lines_=weather_recon_others_=0; weather_recon_flashes_=0; weather_recon_seen_.clear();
        } else if (tick-weather_note_tick_>=15000) {
            weather_note_tick_=tick;
            scene_wind_.log_sway();
            log("zonecull: weather: the player wet %.2f, frost %.2f, sand %.2f (sky over them %.2f); others wet %.2f, frost %.2f, sand %.2f",weather_.body.wet,weather_.body.frost,weather_.body.sand,
                r_.look_link.weather_open()*weather_open_,weather_.others.wet,weather_.others.frost,weather_.others.sand);
            log("zonecull: weather %d (%s): ground wet %.3f, puddles %.3f, rain %.2f, snow %.2f, open %.2f, wind %.1f %.1f, fall %.1f, veil %.2f, leaves %.2f, dust %.2f, trees bend %.2f (ours %.2f), wet surfaces %s, ours drawn %s",
                used,weather_name(used),weather_.wet,weather_.puddle,weather_.rain,weather_.snow,weather_open_,weather_.wind[0],weather_.wind[1],weather_.fall,
                weather_.haze,weather_.leaves,weather_.dust,weather_.bend(),weather_.bend_ours(),zc_weather_wet_off>0 ? "off" : "on",weather_hides(weather_lately(),tick,weather_drawn_tick_,true) ? "yes" : "no");
        }
    } else weather_said_=-2;
    if (weather_recon_until_ && (tick>weather_recon_until_ || zc_weather_log<=0)) {
        log("zonecull: weather recon for weather %d (%s) done: %u weather elements and %u others named, %u screen flashes drawn in the window",
            weather_said_,weather_name(weather_said_),weather_recon_lines_,weather_recon_others_,unsigned(weather_recon_flashes_));
        weather_recon_until_=0;
    }
}
// (step 3) The weather's wind for the zone's swaying pieces, before their update (device.cpp's snapshot): the frame before's.
void look_weather_gusts() {
    SceneWind::Gusts g;
    if (weather_lately() && look_used_.weather_fx && look_used_.sun && !(zc_weather_parts&ZcWindOff)) {
        for (int i=0;i<3;++i) g.moved[i]=weather_.snow_at[i];
        g.clock=weather_.clock; g.bend=weather_.bend();
        g.ours=weather_.bend_ours()*look_used_.weather_wind*weather_open_;
        const float speed=std::sqrt(weather_.wind[0]*weather_.wind[0]+weather_.wind[1]*weather_.wind[1]);
        if (speed>0.01f) g.down[0]=weather_.wind[0]/speed,g.down[1]=weather_.wind[1]/speed;
    }
    scene_wind_.gusts(g);
}
// What the helper takes (look_helper.inl's slot, each hand-off; Slot::weather): nothing with the weather off (Weather
// Effects, or not known) or on a frame it did not run on (our light stopped: its drops would hang still, a flash stand), all of it by how open the zone is (none in a cave's fixed light). Falling rain and snow are
// drawn by look_weather.hpp's passes over the finished result, wet ground by path tracing.
// Whether a zone is open country (its ground grass, sand and rock; no town, dungeon, ship or paved ruin), by its number.
static bool weather_field(int zone) {
    static constexpr uint32_t fields[10]={0x30080b4u,0x20582000u,0x8f3e8000u,0xfbfffff6u,0x311u,0x0u,0x7800000u,0xe0000000u,0xef0u,0x1u};
    return zone>=0 && zone<320 && (fields[zone>>5]>>(zone&31)&1);
}
void look_weather_slot(look::Slot &slot) {
    float *w=slot.weather;
    for (float &v:slot.weather) v=0.f;
    w[27]=weather_field(lamp_zone_) ? 1.f : 0.f;   // (weather or not: the ground's shine, look_bounce.hlsl's truth_shine_at)
    // (step 4) What the weather left on characters, indoors too: it dries, melts and falls off there.
    if (weather_frame_==r_.frame && weather_used_>=0 && look_used_.weather_fx && look_used_.sun && look_used_.weather_characters && look_used_.weather_body>0.f && !(zc_weather_parts&ZcBodyOff)) {
        const float by=look_used_.weather_body;
        const float wet_by=by*weather_left(look_used_.weather_rain),frost_by=by*weather_left(look_used_.weather_snow),sand_by=by*weather_left(look_used_.weather_wind);
        w[28]=weather_.body.packed(wet_by,frost_by,sand_by); w[29]=weather_.others.packed(wet_by,frost_by,sand_by);
        w[30]=light_centre_player_ ? 1.f : 0.f; w[31]=float(weather_rolls.mine>>16)/65536.f;
        w[5]=weather_.wind[0]; w[6]=weather_.wind[1]; w[16]=float(weather_.clock);
    }
    if (weather_frame_!=r_.frame || weather_used_<0 || !look_used_.weather_fx || !look_used_.sun || !(weather_open_>0.f)) return;
    const WeatherState &s=weather_;
    const float open=weather_open_;
    const float rain=zc_weather_parts&ZcRainOff ? 0.f : look_used_.weather_rain, snow=zc_weather_parts&ZcSnowOff ? 0.f : look_used_.weather_snow;
    const float light=look_used_.weather_lightning;
    // (local zonecull wx25: Rain at 0% leaves no wet ground, and rain or snow at 0% none of its mist and thicker air)
    const float wet=weather_left(rain);
    if (zc_weather_wet_off<=0) { w[0]=s.wet*open*wet; w[1]=s.puddle*open*wet; }
    w[2]=s.rain*rain*open; w[3]=s.snow*snow*open;
    if (!(zc_weather_parts&ZcFlashOff)) w[4]=s.lightning.flash*light*open;
    w[5]=s.wind[0]; w[6]=s.wind[1];
    w[7]=1.f;   // (on)
    for (int i=0;i<3;++i) { w[8+i]=float(s.rain_at[i]); w[12+i]=float(s.snow_at[i]); }
    w[11]=s.drop_fall; w[15]=s.flake_fall;
    w[16]=float(s.clock); w[17]=weather_dt_;
    w[18]=s.haze*open*(s.snow>s.rain ? snow : rain);
    const bool bolt=!(zc_weather_parts&ZcBoltOff) && s.lightning.bolt>0.f && light>0.f;
    w[19]=float((zc_weather_parts&ZcCurtainOff ? 0u : unsigned(look::WeatherVeil)) | (zc_weather_parts&ZcRipplesOff ? 0u : unsigned(look::WeatherRipples)) |
                (bolt ? unsigned(look::WeatherBolt) : 0u));
    if (bolt) { w[20]=float(s.lightning.bolt_seed); w[21]=s.lightning.bolt*light*open; }
    w[22]=s.lightning.bolt_way;
    if (zc_weather_parts&ZcDustOn) w[23]=s.cover*snow*open;
    if (!(zc_weather_parts&ZcWindOff)) { w[24]=s.leaves*look_used_.weather_wind*open; w[25]=s.dust*look_used_.weather_wind*open; w[26]=s.drift*look_used_.weather_wind*open; }
    // The air by the weather (thicker mist and air, fainter shafts and streaks, eased over seconds), as far as Weather-Based
    // Fog lets the air follow the weather; each is a factor on the player's own dial (what is off stays off).
    if (!(zc_weather_parts&ZcFogOff) && look_used_.air_fog>0.f) {
        const float falls=s.rain+s.snow>0.25f ? 1.f : 4.f*(s.rain+s.snow);
        const float by=look_used_.air_fog*open*(1.f+(weather_left(s.snow>s.rain ? snow : rain)-1.f)*falls);
        slot.mist*=1.f+(s.mist-1.f)*by; slot.shaft_strength*=1.f+(s.shafts-1.f)*by;
        slot.streaks*=1.f+(s.shafts-1.f)*by; slot.air_thick*=1.f+(s.air-1.f)*by;
    }
}
// A generator's chain of names up to its file (at most eight; the element's own first), read guarded. Any class: the
// zone's weather runs its generators in place, where a spell runs copies (CMoGeneratorClone, all effect_seen takes: step
// 1's recon looked through it and so saw no weather at all).
static unsigned weather_chain(uintptr_t generator,uint32_t (&chain)[8],uintptr_t &table) {
    unsigned n=0;
    __try {
        uintptr_t p=generator;
        table=*reinterpret_cast<const uintptr_t *>(p);
        while (n<8) {
            chain[n++]=*reinterpret_cast<const uint32_t *>(p+0x20);
            const auto parent=*reinterpret_cast<const uintptr_t *>(p+0x28);
            const auto next=parent ? *reinterpret_cast<const uintptr_t *>(parent) : 0;
            if (!next || next==p) break;
            p=next;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return n;
}
static uint32_t weather_leaf(uintptr_t generator) {
    __try { return *reinterpret_cast<const uint32_t *>(generator+0x20); } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// From the ordered effect dispatch while a weather with pictures of its own is on (weather_watch_): whether this element is
// the game's own rain, snow or lightning and ours is drawn in its place (its draws are then dropped, as a lamp's glow
// card's). The game's lightning (thunder: its cloud sky lit up for a moment every 3.33 s, on the beat; seen 2026-12-22)
// holds ours back from the moment it appears while it is not hidden (WeatherLightning::game_flash), so the flashes of both
// together stay few; hidden, only ours are left. Each generator is told once (by its place and name), forgotten on a new zone.
bool look_weather_hides(uintptr_t element) {
    const uintptr_t generator=effect_generator(element);
    if (!generator) return false;
    const uint32_t leaf=weather_leaf(generator);
    if (!leaf) return false;
    if (weather_known_.size()>4096) weather_known_.clear();   // (spells' copies come and go)
    auto it=weather_known_.find(uint64_t(generator)<<32|leaf);
    if (it==weather_known_.end()) {
        uint32_t chain[8]{};
        uintptr_t table=0;
        const unsigned links=weather_chain(generator,chain,table);
        if (!links) return false;   // (not read: asked again at its next draw)
        uint8_t kind=0;
        for (unsigned k=2;k<links;++k)
            if (chain[k]==effect_tag("weat")) {
                kind=uint8_t(weather_picture(chain[k-1],chain[0]));
                if (!kind && weather_smoke(chain[k-1],chain[0])) kind=4;
                break;
            }
        it=weather_known_.emplace(uint64_t(generator)<<32|leaf,kind).first;
    }
    const int kind=weather_kind_now_=it->second;
    // (local zonecull wx25) A dial at 0% means none at all: the game's own goes too, whether or not ours is drawn (it lies in
    // the picture DLSS and Ray Reconstruction gather over frames, with no motion of its own, and smeared: 2026-12-23).
    if (kind && !(zc_weather_parts&ZcHideGameOff) && look_used_.weather_fx && look_used_.sun && weather_lately() &&
        !((kind==1 ? look_used_.weather_rain : kind==3 ? look_used_.weather_lightning : look_used_.weather_snow)>0.f)) {
        if (!weather_none_said_) {
            weather_none_said_=true;
            log("zonecull: weather: the game's own %s left out (its dial is at 0%%) from frame %llu",kind==1 ? "rain" : kind==3 ? "lightning" : "snow",static_cast<unsigned long long>(r_.frame));
        }
        return true;
    }
    if (kind==4) return false;
    if (kind==3) {
        const uint64_t tick=GetTickCount64();
        if (!(zc_weather_parts&(ZcHideGameOff|ZcFlashOff)) && look_used_.weather_lightning>0.f && weather_.storm>0 &&
            weather_hides(weather_lately(),tick,weather_drawn_tick_,weather_open_>=0.5f && weather_.covers(1))) {
            if (!weather_dark_said_) {
                weather_dark_said_=true;
                log("zonecull: weather: the game's own lightning hidden under ours from frame %llu",static_cast<unsigned long long>(r_.frame));
            }
            weather_.lightning.game_hidden();
            return true;
        }
        if (tick-weather_lit_tick_>=500) {   // (its start: were it drawn all through a storm, ours would never come)
            weather_.lightning.game_flash();
            if (zc_weather_log>0) log("zonecull: weather: the game's own lightning at frame %llu: ours held back",static_cast<unsigned long long>(r_.frame));
        }
        weather_lit_tick_=tick;
        return false;
    }
    if (!kind || (zc_weather_parts&ZcHideGameOff)) return false;
    if (!weather_hides(weather_lately(),GetTickCount64(),weather_drawn_tick_,weather_open_>=0.5f && weather_.covers(kind))) return false;
    const bool hide=kind==1 ? !(zc_weather_parts&ZcRainOff) && look_used_.weather_rain>0.f : !(zc_weather_parts&ZcSnowOff) && look_used_.weather_snow>0.f;
    if (hide && !weather_hid_said_) {
        weather_hid_said_=true;
        log("zonecull: weather: the game's own %s hidden under ours from frame %llu",kind==1 ? "rain" : "snow",static_cast<unsigned long long>(r_.frame));
    }
    return hide;
}
// (local zonecull wx25) Whether this element of the game's own rain or snow (weather_kind_now_, not hidden) goes into the
// names layer, over the finished light at the window's size, as names do: in the world picture DLSS and Ray Reconstruction
// gather it over frames, and as it has no motion of its own it smears (Weather Effects off, Beaucedine, 2026-12-23). Only
// while ours does not fall: under our haze its smoke stays where it was. zc-weather-parts' "hide off" leaves the game's alone.
bool weather_layer_scope_=false,weather_layer_said_=false;
bool look_weather_layered() {
    if (!weather_kind_now_ || weather_kind_now_==3 || (zc_weather_parts&ZcHideGameOff) || stereo_.mode || !look_used_.look || !look_used_.names_after) return false;
    if (weather_drawn_tick_ && GetTickCount64()-weather_drawn_tick_<250) return false;
    return true;
}
// A full-screen flash of the game's (effect_flash_draw, each it draws): ours hold back for a second.
void look_weather_flash() {
    if (lamp_halo_hidden_) return;   // (inside an element hidden under ours: this draw is dropped, nobody sees it)
    weather_.lightning.game_flash();
    if (weather_recon_until_) ++weather_recon_flashes_;   // (does the weather flash by itself?)
}
// The water's pieces near the eye, for the rings of rain on it where nothing mirrors (look_helper.inl fills the slot's
// for the mirrors, sorted): only while rings are drawn, no copy, no sort, those within a splash's reach.
void look_weather_water(look::Slot &slot,const std::vector<SceneryRenderer::Water> &water) {
    if (!(slot.weather[2]>0.f) || !(uint32_t(slot.weather[19])&look::WeatherRipples)) return;
    const float ex=light_centre_.x,ez=light_centre_.z,reach=40.f;   // (the player; the eye stands within some 15 units, a splash within 19 of it)
    for (const SceneryRenderer::Water &w:water) {
        if (slot.water_count>=16) break;
        if (w.box[0]>ex+reach || w.box[2]<ex-reach || w.box[1]>ez+reach || w.box[3]<ez-reach) continue;
        slot.water_height[slot.water_count]=w.height; memcpy(slot.water_box[slot.water_count++],w.box,sizeof w.box);
    }
}
// ... while the recon runs (zc-weather-log.flag, 60 s from each change of weather): each element whose chain has a 'weat'
// folder, named once, and up to 24 others that first show then (should the weather draw outside that folder).
void look_weather_effect(uintptr_t element,uintptr_t method) {
    if (GetTickCount64()>weather_recon_until_ || weather_recon_lines_>=64) return;
    const uintptr_t generator=effect_generator(element);
    uint32_t chain[8]{};
    uintptr_t table=0;
    const unsigned links=generator ? weather_chain(generator,chain,table) : 0;
    unsigned at=0;
    for (unsigned k=1;k<links && !at;++k) if (chain[k]==effect_tag("weat")) at=k;
    if (!at && weather_recon_others_>=24) return;
    uint64_t key=uint64_t(method)*0x9E3779B97F4A7C15ull;
    for (unsigned k=0;k<links;++k) key=(key^chain[k])*0x100000001B3ull;
    if (std::find(weather_recon_seen_.begin(),weather_recon_seen_.end(),key)!=weather_recon_seen_.end()) return;
    weather_recon_seen_.push_back(key);
    char names[8*6+1]{};
    size_t n=0;
    for (unsigned k=0;k<links;++k) {
        for (unsigned b=0;b<4;++b) { const char c=char((chain[k]>>(8*b))&0xFF); names[n++]=c>=0x20 && c<0x7F ? c : '.'; }
        if (k+1<links) names[n++]='<';
    }
    static const uintptr_t base=reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    static const char *const kinds[4]={"left as it is","the game's rain","the game's snow","the game's lightning"};
    if (at) ++weather_recon_lines_; else ++weather_recon_others_;
    log("zonecull: weather recon: weather %d (%s): %s element: draw +0x%X, its generator's class +0x%X, chain %s%s%s",weather_said_,weather_name(weather_said_),
        at ? "a weather" : "another",unsigned(method-base),table ? unsigned(table-base) : 0u,links ? names : "none",at ? ": " : "",
        at ? kinds[at>=2 ? weather_picture(chain[at-1],chain[0]) : 0] : "");
}
