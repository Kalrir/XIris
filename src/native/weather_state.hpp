#pragma once
// (local zonecull weather, step 1) The weather as the path tracer's wet surfaces take it: the game's weather id
// (FFXiMain's byte behind "66 A1 ?? ?? ?? ?? 66 3D ?? ?? 72", the HorizonXI add-ons' read: client_discovery's
// discover_weather) to a profile, and the timers that soak and dry the ground. Pure (no game, no D3D): unit-tested by
// tests/weather-state-test.cpp. Ids as LSB's weather.yaml and Ashita's enums: 0 none, 1 sunshine, 2 clouds, 3 fog, 4/5 hot
// spell/heat wave, 6/7 rain/squall, 8/9 dust/sand storm, 10/11 wind/gales, 12/13 snow/blizzards, 14/15 thunder/
// thunderstorms, 16/17 auroras/stellar glare, 18/19 gloom/darkness.
#include <cmath>
#include <cstdint>
#include "../rtworker/look_weather_moves.hlsli"   // (where the movement and the clock wrap)

namespace xi12::native {

inline const char *weather_name(int id) {
    static const char *const names[20] = {"none", "sunshine", "clouds", "fog", "hot spell", "heat wave", "rain", "squall",
        "dust storm", "sand storm", "wind", "gales", "snow", "blizzards", "thunder", "thunderstorms", "auroras", "stellar glare",
        "gloom", "darkness"};
    return id >= 0 && id < 20 ? names[id] : "unknown";
}

// What a weather does to the ground: `rain` how hard it rains (0 none; 0.6 rain, thunder; 1 squall, thunderstorms), `snow`
// how hard it snows (no wetness), `soak` the seconds from dry to fully wet while it rains, `dry` the seconds from fully
// wet to dry once it stops (sunshine and heat 2x faster, clouds 0.7x as fast). (step 2) `wind` the wind's speed and
// `fall` the drops' or flakes' (units a second), `haze` how much the falling water or snow veils the distance, `storm`
// lightning (0 none, 1 thunder, 2 thunderstorms); the air (feature 5): `mist`, `shafts` and `air` the factors on ground
// mist, light shafts and streaks, and the air's thickness.
// (step 3) `leaves` how many leaves and bits of straw the wind carries, `dust` how much dust it drives over dry ground,
// `drift` how much of it fills the air (the dust and sand storms alone).
struct WeatherProfile { float rain, snow, soak, dry, wind, fall, haze; int storm; float mist, shafts, air, leaves = 0.f, dust = 0.f, drift = 0.f; };
constexpr float kWeatherSoak = 90.f, kWeatherDry = 300.f;
// (step 3) A swaying piece's own share of the sway, 0 upright to 1 as far as it goes, at its place (x, z; `own` its hash):
// it leans with the wind, further while a front passes, and quivers. `moved` and `clock`: WeatherState's snow_at, clock.
inline float weather_sway(float x, float z, float own, const double (&moved)[3], double clock, float bend) {
    const float front = weather_moves::front_at(x, z, float(moved[0]), float(moved[2]));
    const float quiver = float(std::sin(clock * double(weather_moves::quiver_rate(own)) + 6.2831853 * own));
    const float v = bend * (0.25f + 0.65f * front + (0.05f + 0.1f * front) * quiver);
    return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f;
}
// ... and any other plant (the game sways few): how far its top leans down the wind and across it, in units, by its height.
// Grass bows by up to a third of its height, a tall tree's crown by half a unit.
struct WeatherLean { float along, across; };
inline WeatherLean weather_lean(float x, float z, float own, float tall, const double (&moved)[3], double clock, float bend) {
    const float front = weather_moves::front_at(x, z, float(moved[0]), float(moved[2]));
    const float swing = float(std::sin(clock * double(weather_moves::swing_rate(tall, own)) + 6.2831853 * own));
    const float turn = float(std::sin(clock * double(weather_moves::swing_rate(0.6f * tall, 1.f - own)) + 40. * own));
    const float reach = tall < 1.5f ? 0.3f * tall : tall < 16.5f ? 0.45f + 0.01f * (tall - 1.5f) : 0.6f;
    return {reach * bend * (0.2f + 0.5f * front + (0.1f + 0.2f * front) * swing), reach * bend * (0.05f + 0.12f * front) * turn};
}
inline WeatherProfile weather_profile(int id) {
    switch (id) {
    case 3: return {0.f, 0.f, kWeatherSoak, kWeatherDry, 0.5f, 9.f, 0.f, 0, 1.8f, 0.6f, 1.3f};
    case 6: return {0.55f, 0.f, kWeatherSoak, kWeatherDry, 1.5f, 9.f, 0.35f, 0, 1.3f, 0.4f, 1.15f};
    case 7: return {1.f, 0.f, kWeatherSoak * 0.5f, kWeatherDry, 5.5f, 12.5f, 0.8f, 0, 1.6f, 0.2f, 1.4f, 0.35f};
    case 14: return {0.5f, 0.f, kWeatherSoak, kWeatherDry, 2.8f, 9.5f, 0.35f, 1, 1.2f, 0.4f, 1.15f};
    case 15: return {0.85f, 0.f, kWeatherSoak * 0.5f, kWeatherDry, 4.f, 11.5f, 0.65f, 2, 1.5f, 0.2f, 1.35f, 0.25f};
    case 8: return {0.f, 0.f, kWeatherSoak, kWeatherDry, 6.f, 9.f, 0.f, 0, 1.5f, 0.6f, 1.4f, 0.3f, 0.8f, 0.6f};
    case 9: return {0.f, 0.f, kWeatherSoak, kWeatherDry, 9.f, 9.f, 0.f, 0, 1.5f, 0.6f, 1.4f, 0.4f, 1.f, 1.f};
    case 10: return {0.f, 0.f, kWeatherSoak, kWeatherDry * 0.6f, 6.f, 9.f, 0.f, 0, 0.6f, 1.f, 1.f, 0.6f, 0.45f};
    case 11: return {0.f, 0.f, kWeatherSoak, kWeatherDry * 0.5f, 10.5f, 9.f, 0.f, 0, 0.4f, 0.9f, 1.1f, 1.f, 0.9f};
    case 12: return {0.f, 0.6f, kWeatherSoak, kWeatherDry, 0.9f, 1.1f, 0.3f, 0, 1.2f, 0.7f, 1.1f};
    case 13: return {0.f, 1.f, kWeatherSoak, kWeatherDry, 8.8f, 2.4f, 1.f, 0, 1.5f, 0.3f, 1.4f};
    case 18: case 19: return {0.f, 0.f, kWeatherSoak, kWeatherDry, 0.5f, 9.f, 0.f, 0, 1.2f, 0.5f, 1.2f};
    case 1: case 4: case 5: return {0.f, 0.f, kWeatherSoak, kWeatherDry * 0.5f, 0.5f, 9.f, 0.f, 0, 1.f, 1.f, 1.f};
    case 2: return {0.f, 0.f, kWeatherSoak, kWeatherDry / 0.7f, 0.5f, 9.f, 0.f, 0, 1.f, 1.f, 1.f};
    default: return {0.f, 0.f, kWeatherSoak, kWeatherDry, 0.5f, 9.f, 0.f, 0, 1.f, 1.f, 1.f};
    }
}

// (step 2) The game's own weather pictures, by a zone's names (each zone's file has a folder 'weat' with one folder a
// weather, `folder`; `leaf` the element's own name; four letters each, the first in the low byte): 1 falling rain and its
// ripples, 2 falling snow, 3 lightning, 0 anything else (clouds, sun, moon, stars, blown snow smoke: always the game's).
inline int weather_picture(uint32_t folder, uint32_t leaf) {
    const auto tag = [](const char *s) { return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24; };
    const char n[4] = {char(leaf), char(leaf >> 8), char(leaf >> 16), char(leaf >> 24)};
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto starts = [&](const char *s) { return n[0] == s[0] && n[1] == s[1] && n[2] == s[2]; };
    const bool copy = n[0] == '~' && digit(n[1]);   // ("~1ra": a second picture of a set)
    if (folder == tag("rain") || folder == tag("squl"))
        return starts("rai") || starts("ham") || (copy && ((n[2] == 'r' && (n[3] == 'a' || digit(n[3]))) || (n[2] == 'h' && digit(n[3])))) ? 1 : 0;
    if (folder == tag("snow") || folder == tag("bliz"))
        return starts("snw") || starts("snb") || starts("snt") || leaf == tag("snow") || (n[0] == 's' && n[1] == 'n' && digit(n[2]) && digit(n[3])) ||
               (copy && ((n[2] == 's' && (n[3] == 'n' || digit(n[3]))) || (digit(n[2]) && digit(n[3])))) ? 2 : 0;
    if (folder == tag("thdr") || folder == tag("bolt"))
        return starts("lig") || starts("thd") ? 3 : 0;
    return 0;
}

// (local zonecull wx25) The rest of a snow's own pictures, the snow smoke blown along: the game's under ours, but gone too
// where Snow stands at 0% (nothing falls then, neither ours nor the game's).
inline bool weather_smoke(uint32_t folder, uint32_t leaf) {
    const auto tag = [](const char *s) { return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24; };
    const char a = char(leaf), c = char(leaf >> 16), d = char(leaf >> 24);
    return (folder == tag("snow") || folder == tag("bliz")) && (leaf == tag("smok") || (a == '~' && c == 'm' && d >= '0' && d <= '9'));
}
// How much of a weather's look on the ground and in the air stays with its dial at `share` (0 to 1): whole from a quarter up.
inline float weather_left(float share) { return share >= 0.25f ? 1.f : share > 0.f ? 4.f * share : 0.f; }

// Whether the game's own rain or snow is dropped this moment: only while ours is really seen in its place. `lately`: the
// weather ran for this picture or the last one (our light can stop at any time: the look or its light off, the helper gone, a zone without
// a sun; the effects may draw before or after it in a frame, so the picture before counts), `drawn_tick` when the helper last
// said it drew ours (0: never), `covered` whether enough of ours falls by now (WeatherState::covers).
inline bool weather_hides(bool lately, uint64_t tick, uint64_t drawn_tick, bool covered) {
    return covered && lately && drawn_tick && tick - drawn_tick < 250;
}

// (step 2) Lightning: a strike is 1 to 3 flashes 0.36 to 0.7 s apart, each up within 0.03 s and gone over about 0.4 s with
// a small flicker (6 %, no flash of its own), 4 s at least between strikes: large flashes at more than 3 a second can bring
// on a seizure. So never more than 2 of ours begin in any second, which leaves room for one of the game's own, and none
// within a second after one of the game's (`game_flash`): the rest of a strike under way is dropped. Once the game has
// flashed, our strikes are single flashes for half a minute (its own come every 3.33 s where it draws them), leaving room for
// two of its own. What the game flashes by itself
// is its own: three of its flashes in a second stay three. `flash` is 0 to 1; what it does to the
// picture is capped again where it is drawn (look_weather.hlsl). A strike may show its bolt: `bolt_seed` (a new one each
// time, 0: none yet), `bolt_way` its compass way (radians) and `bolt` how bright it stands, 0 to 1.
// The strikes come at random, 8 to 25 s apart in thunder, 5 to 13 in thunderstorms; the game's lightning never starts one
// (until a recon in game has shown what it draws).
struct WeatherLightning {
    static constexpr float kFlashGap = 0.36f, kStrikeGap = 4.f, kSecond = 1.05f, kAfterGame = 1.05f, kGameSeen = 30.f;
    float flash = 0.f, bolt = 0.f, bolt_way = 0.f;
    uint32_t bolt_seed = 0;
    uint32_t begun = 0;   // flashes begun since the start (the log's count)
    void reset() {   // (the gap between strikes counts from here too; what the game flashed still counts)
        flash = bolt = 0.f, pulses_ = next_ = 0, peak_ = since_ = 0.f, age_ = 100.f, wait_ = 6.f, showing_ = false;
    }
    void seed(uint32_t s) { random_ = s ? s : 1u; }
    // The game flashed the screen itself (each frame it does).
    void game_flash() {
        held_ = kAfterGame, seen_ = kGameSeen;
        pulses_ = next_;
    }
    // The game's own are hidden under ours: no room to leave for them any more (what `held_` has left still runs out).
    void game_hidden() { seen_ = 0.f; }
    // The picture went without ours for a while (nothing was sent): what stood is not taken up again, a second rise.
    void cut() {
        flash = bolt = peak_ = 0.f, showing_ = false;
        pulses_ = next_;
    }
    void step(float dt, int storm) {
        dt = dt > 0.f ? (dt < 0.5f ? dt : 0.5f) : 0.f;
        since_ += dt, age_ += dt, before_ += dt, clock_ += dt;
        if (clock_ >= kTurn) clock_ -= kTurn;
        if (held_ > 0.f) held_ -= dt;
        if (seen_ > 0.f) seen_ -= dt;
        if (storm > 0 && held_ <= 0.f && next_ >= pulses_ && since_ >= kStrikeGap && (wait_ -= dt) <= 0.f) begin(storm);
        if (next_ < pulses_ && held_ <= 0.f && age_ >= gap_ && before_ >= kSecond) {   // the next flash of the strike
            peak_ = next_ ? 0.35f + 0.55f * unit() : 0.65f + 0.35f * unit();
            tau_ = 0.09f + 0.07f * unit();
            gap_ = kFlashGap + 0.34f * unit();
            before_ = since_;   // (the one before it: two at most in a second)
            age_ = since_ = 0.f;
            ++next_, ++begun;
        }
        const float up = age_ < 0.03f ? age_ / 0.03f : 1.f, down = age_ < 0.03f ? 1.f : std::exp(-(age_ - 0.03f) / tau_);
        const float shape = peak_ * up * down * (0.97f + 0.03f * std::sin(clock_ * 95.f));
        flash = shape < 0.004f || !(peak_ > 0.f) ? 0.f : shape > 1.f ? 1.f : shape;
        // (the bolt stands a little longer than its light, dimmer between the flashes)
        const float stay = showing_ && pulses_ ? 0.25f * std::exp(-age_ / 0.25f) : 0.f;
        bolt = showing_ ? (flash > stay ? flash : stay) : 0.f;
        if (bolt < 0.01f) bolt = 0.f;
        if (next_ >= pulses_ && flash <= 0.f && bolt <= 0.f) showing_ = false;
    }
private:
    static constexpr float kTurn = 6.2831853f;   // (95 a second: whole turns over it)
    uint32_t random_ = 0x9E3779B9u, serial_ = 0;
    int pulses_ = 0, next_ = 0;            // the strike's flashes, and those begun
    float age_ = 100.f, since_ = 100.f, before_ = 100.f;    // seconds since the newest flash began (twice: `since_` is the strikes' gap), and since the one before it
    float held_ = 0.f, seen_ = 0.f;        // seconds ours still holds back after a flash of the game's, and still keeps to single flashes
    float gap_ = 0.f, peak_ = 0.f, tau_ = 0.1f, wait_ = 6.f, clock_ = 0.f;
    bool showing_ = false;
    float unit() {   // 0 to 1 (xorshift)
        random_ ^= random_ << 13, random_ ^= random_ >> 17, random_ ^= random_ << 5;
        return float(random_ >> 8) / 16777216.f;
    }
    void begin(int storm) {
        const float n = unit();
        pulses_ = seen_ > 0.f || n < 0.3f ? 1 : n < 0.75f ? 2 : 3;
        next_ = 0, gap_ = 0.f, age_ = age_ < kFlashGap ? age_ : 100.f;
        if (age_ < kFlashGap) gap_ = kFlashGap;
        wait_ = storm > 1 ? 5.f + 8.f * unit() : 8.f + 17.f * unit();
        showing_ = unit() < (storm > 1 ? 0.6f : 0.35f);
        if (showing_) {
            bolt_way = 6.2831853f * unit();
            bolt_seed = (++serial_ & 0xFFu) << 16 | (random_ & 0xFFFFu);   // (a float holds it whole)
            if (!bolt_seed) bolt_seed = 1;
        }
    }
};

// (step 4) What the weather leaves on a body, each 0 to 1, slowly both ways: `wet` rain (soaked in two and a half minutes,
// dry again in four), `frost` snow and rime (over three minutes in the open; as long to melt once out of the snow, five under
// a roof while it still snows, and it leaves the body damp), `sand` a dust or sand storm's (over three minutes; gone in
// four, washed off by rain in under one). `open`: how
// much of the sky is over it (0 to 1). A light rain or snow never covers it as a squall or a blizzard does.
struct WeatherCoat {
    float wet = 0.f, frost = 0.f, sand = 0.f;
    uint32_t turn = 0;   // how often it began on a clean body (each time it gathers in another pattern: weather_roll.hpp)
    bool clean() const { return !(wet > 0.f || frost > 0.f || sand > 0.f); }
    static float most_wet(const WeatherProfile &p) { return p.rain > 0.f ? (p.rain < 0.88f ? 0.6f + 0.45f * p.rain : 1.f) : 0.f; }
    static float most_frost(const WeatherProfile &p) { return p.snow > 0.f ? 0.25f + 0.75f * p.snow : 0.f; }
    static float most_sand(const WeatherProfile &p) { return p.drift > 0.f ? 0.3f + 0.7f * p.drift : 0.f; }
    // Out in this weather for a while already (whoever stands about in a zone as it is entered).
    void settle(const WeatherProfile &p) { wet = most_wet(p), frost = most_frost(p), sand = most_sand(p); }
    void step(float dt, const WeatherProfile &p, float open) {
        open = open > 0.f ? (open < 1.f ? open : 1.f) : 0.f;
        const bool was_clean = clean();
        const auto rise = [&](float &v, float most, float rate) { if (v < most) v = v + dt * rate < most ? v + dt * rate : most; };
        const auto fall = [&](float &v, float rate) { v = v > dt * rate ? v - dt * rate : 0.f; };
        const float falls = p.rain * open;
        if (falls > 0.02f) {
            rise(wet, most_wet(p), open * (0.35f + p.rain) / 200.f);
            fall(frost, falls / 45.f), fall(sand, falls / 45.f);
        } else if (!(frost > 0.f) || p.snow * open > 0.02f)   // (melting frost keeps it wet; in the snow it freezes dry)
            fall(wet, (p.dry < 200.f ? 1.6f : 1.f) / 240.f);
        if (p.snow * open > 0.02f) rise(frost, most_frost(p), open * (0.4f + 0.6f * p.snow) / 200.f);
        else if (frost > 0.f) {
            const float before = frost;
            fall(frost, p.snow > 0.f ? 1.f / 300.f : 1.f / 200.f);
            rise(wet, 0.6f, 0.9f * (before - frost) / (dt > 1e-4f ? dt : 1e-4f));
        }
        if (p.drift * open > 0.02f) rise(sand, most_sand(p), open * (0.4f + 0.6f * p.drift) / 200.f);
        else fall(sand, 1.f / 240.f);
        if (was_clean && !clean()) ++turn;
    }
    // Three bytes in a float that holds them whole (look::Slot::weather's [28], [29]); each times its dial.
    float packed(float wet_by, float frost_by, float sand_by) const {
        const auto byte = [](float v) { return uint32_t((v > 0.f ? (v < 1.f ? v : 1.f) : 0.f) * 255.f + 0.5f); };
        return float(byte(wet * wet_by) | byte(frost * frost_by) << 8 | byte(sand * sand_by) << 16);
    }
};

// The ground's state: `wet` 0 dry to 1 soaked (surfaces darken and shine), `puddle` 0 to 1 how full the hollows are
// (they fill once wet passes 0.6, at two thirds of the soak rate, and dry 2x slower than the surfaces), `rain`/`snow`
// eased toward the profile's over 4 s. `zone_in`: a new zone (or the first frame): dry, and for the next 8 s a weather
// that rains starts the ground at wet 0.7 / puddles 0.35 (a zone entered in the rain is not dry; the id can arrive a
// moment after the zone), and falls at its full strength at once, wind and air too.
struct WeatherState {
    float wet = 0.f, puddle = 0.f, rain = 0.f, snow = 0.f;
    float fresh = 0.f;   // seconds left in which a raining weather starts the ground wet
    // (step 2) The wind (units a second; its way wanders slowly, its strength gusts), how fast drops and flakes fall, the
    // veil over the distance, how far rain drops and snow flakes have moved since the start (their speed summed up, so a
    // change of wind never makes them jump; wrapped where every use of it repeats: look_weather_moves.hlsli), the snow lying on open ground (0 to 1: 240 s to whole, 300
    // to none), the air's factors (feature 5) and a clock (seconds, wrapped at an hour).
    float wind[2]{}, fall = 9.f, drop_fall = 9.f, flake_fall = 1.1f, haze = 0.f, cover = 0.f;
    double rain_at[3]{}, snow_at[3]{}, clock = 0.;
    bool rain_full = false, snow_full = false;   // (covers)
    float mist = 1.f, shafts = 1.f, air = 1.f;
    float leaves = 0.f, dust = 0.f, drift = 0.f;   // (step 3; dust as the dry ground gives it: none once it is wet)
    float way = 0.7f, blow = 0.5f;   // the wind's own way (radians) and speed before its gusts
    int storm = 0;
    WeatherLightning lightning;
    WeatherCoat body, others;   // (step 4) the player's, kept from zone to zone, and that of whoever stands in the open
    void zone_in() {
        const uint32_t turn = others.turn + 1;
        others = {}, others.turn = turn;
        wet = puddle = rain = snow = 0.f; fresh = 8.f;
        haze = cover = leaves = dust = drift = 0.f; mist = shafts = air = 1.f; storm = 0;
        rain_full = snow_full = false;
        lightning.reset();
    }
    // Whether enough of ours falls to stand for the game's rain (kind 1) or snow (2), weather_picture's kinds: from half
    // of the weather's own amount until the last of it is gone, so neither its start nor its end is bare.
    bool covers(int kind) const { return kind == 1 ? rain_full : kind == 2 && snow_full; }
    // `dt` seconds since the last step (clamped to 0..0.5: a long stall does not dry the ground at once), `id` the weather,
    // `open` how much of the sky is over the player.
    void step(float dt, int id, float open = 1.f) {
        dt = dt > 0.f ? (dt < 0.5f ? dt : 0.5f) : 0.f;
        const WeatherProfile p = weather_profile(id);
        body.step(dt, p, open);
        others.step(dt, p, 1.f);
        if (fresh > 0.f) {
            fresh -= dt;
            if (p.rain > 0.f || p.snow > 0.f || p.drift > 0.f) others.settle(p);
            if (p.rain > 0.f) { wet = wet > 0.7f ? wet : 0.7f; puddle = puddle > 0.35f ? puddle : 0.35f; }
            if (p.leaves > 0.f || p.dust > 0.f) leaves = p.leaves, dust = p.dust, drift = p.drift, blow = p.wind;   // (a zone entered in the wind)
            if (p.rain > 0.f || p.snow > 0.f) {
                rain = p.rain, snow = p.snow, haze = p.haze, mist = p.mist, shafts = p.shafts, air = p.air;
                fall = p.fall, blow = p.wind, fresh = 0.f;
            }
        }
        if (p.rain > 0.f) {
            wet += dt / p.soak;
            if (wet > 0.6f) puddle += dt / (p.soak * 1.5f);
        } else {
            wet -= dt / p.dry;
            puddle -= dt / (2.f * p.dry);
        }
        wet = wet < 0.f ? 0.f : wet > 1.f ? 1.f : wet;
        puddle = puddle < 0.f ? 0.f : puddle > 1.f ? 1.f : puddle;
        const auto ease = [&](float &v, float to) { const float k = dt / 4.f; v = v < to ? (v + k < to ? v + k : to) : (v - k > to ? v - k : to); };
        ease(rain, p.rain);
        ease(snow, p.snow);
        ease(leaves, p.leaves);
        ease(dust, p.dust * (1.f - wet));
        ease(drift, p.drift);
        rain_full = rain > 0.f && (rain_full || (p.rain > 0.f && rain >= 0.5f * p.rain));
        snow_full = snow > 0.f && (snow_full || (p.snow > 0.f && snow >= 0.5f * p.snow));
        // (step 2)
        const auto toward = [&](float &v, float to, float seconds) { v += (to - v) * (dt / seconds < 1.f ? dt / seconds : 1.f); };
        clock += dt;
        if (clock >= weather_moves::kClockWrap) clock -= weather_moves::kClockWrap;
        toward(blow, p.wind, 3.f);
        // (with nothing falling the next weather's own speed at once: no drop shows the change)
        if (rain <= 0.f && snow <= 0.f) fall = p.fall; else if (p.rain > 0.f || p.snow > 0.f) toward(fall, p.fall, 2.f);
        toward(haze, p.haze, 4.f);
        toward(mist, p.mist, 4.f), toward(shafts, p.shafts, 4.f), toward(air, p.air, 4.f);
        // the wind: gusts of about 5, 12 and 30 seconds, its way 25 degrees to either side over minutes (each a whole number of turns in the clock's hour)
        const float turn = 6.2831853f * float(clock / weather_moves::kClockWrap);
        const float gust = 1.f + 0.22f * std::sin(turn * 300.f) + 0.16f * std::sin(turn * 701.f + 1.3f) + 0.18f * std::sin(turn * 120.f + 4.f);
        const float at = way + 0.3f * std::sin(turn * 41.f) + 0.14f * std::sin(turn * 97.f + 2.f);
        wind[0] = blow * gust * std::cos(at), wind[1] = blow * gust * std::sin(at);
        drop_fall = p.snow > 0.f ? 9.f : fall, flake_fall = p.snow > 0.f ? (fall < 3.f ? fall : 3.f) : 1.1f;   // (each its own while one gives way to the other)
        const float drop[3] = {wind[0], drop_fall, wind[1]}, flake[3] = {wind[0], flake_fall, wind[1]};
        for (int i = 0; i < 3; ++i) {   // (+y is down)
            rain_at[i] = wrapped(rain_at[i] + double(drop[i]) * dt);
            snow_at[i] = wrapped(snow_at[i] + double(flake[i]) * dt);
        }
        cover += p.snow > 0.f ? dt * p.snow / 240.f : p.rain > 0.f ? -dt / 60.f : -dt / 300.f;
        cover = cover < 0.f ? 0.f : cover > 1.f ? 1.f : cover;
        storm = p.storm;
        lightning.step(dt, storm);
    }
    // (step 3) How far trees bend in this wind (0 to 1 in its strongest gusts), and how much of their sway is ours by then
    // (0: a light air, the game's own sway; the whole of it from some 4.5 units a second).
    float bend() const { const float v = (std::sqrt(wind[0] * wind[0] + wind[1] * wind[1]) - 1.5f) / 10.f; return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; }
    float bend_ours() const { const float v = (blow - 2.f) / 2.5f; return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; }
    static double wrapped(double v) { return v >= weather_moves::kMovedWrap ? v - weather_moves::kMovedWrap : v < 0. ? v + weather_moves::kMovedWrap : v; }
};

} // namespace xi12::native
