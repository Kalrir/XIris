// (local zonecull weather) The weather's profile and the ground's soak/dry timers (src/native/weather_state.hpp), offline.
#include "weather_state.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

using namespace xi12::native;
namespace moves = xi12::weather_moves;   // (the shader's own text)
static void run(WeatherState &s, int id, float seconds) { for (float t = 0.f; t < seconds; t += 0.1f) s.step(0.1f, id); }
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    CHECK(!std::strcmp(weather_name(6), "rain") && !std::strcmp(weather_name(15), "thunderstorms") && !std::strcmp(weather_name(19), "darkness"));
    CHECK(!std::strcmp(weather_name(-1), "unknown") && !std::strcmp(weather_name(20), "unknown"));
    for (int id : {6, 7, 14, 15}) CHECK(weather_profile(id).rain > 0.f);
    for (int id : {0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 255}) CHECK(weather_profile(id).rain == 0.f);
    CHECK(weather_profile(12).snow > 0.f && weather_profile(13).snow > weather_profile(12).snow);
    // Dry ground soaks in 90 s of rain (45 s of a squall); puddles only once past 0.6.
    WeatherState s;
    run(s, 6, 30.f);
    CHECK(std::fabs(s.wet - 30.f / 90.f) < 0.01f && s.puddle == 0.f);
    run(s, 6, 61.f);
    CHECK(s.wet == 1.f && s.puddle > 0.f && s.puddle < 1.f);
    run(s, 6, 150.f);
    CHECK(s.puddle == 1.f);
    WeatherState q;
    run(q, 7, 46.f);
    CHECK(q.wet == 1.f);
    // The rain eases in over 4 s.
    WeatherState e;
    e.step(0.1f, 6);
    CHECK(e.rain > 0.f && e.rain < 0.1f);
    run(e, 6, 5.f);
    CHECK(std::fabs(e.rain - weather_profile(6).rain) < 1e-4f);
    // Drying: 300 s to dry (fog: the base); sunshine dries 2x faster; puddles dry 2x slower than the surfaces.
    WeatherState a = s, b = s;
    run(a, 1, 100.f);
    run(b, 3, 100.f);
    CHECK(a.wet < b.wet && std::fabs((1.f - a.wet) - 2.f * (1.f - b.wet)) < 0.02f);
    run(b, 3, 210.f);
    CHECK(b.wet == 0.f && b.puddle > 0.f);
    // Snow wets nothing.
    WeatherState n;
    run(n, 13, 60.f);
    CHECK(n.wet == 0.f && n.puddle == 0.f && n.snow > 0.9f);
    // A zone entered in the rain starts wet (the id may come a moment late); one entered dry stays dry.
    WeatherState z;
    z.zone_in();
    run(z, 0, 2.f);
    CHECK(z.wet == 0.f);
    run(z, 6, 0.2f);
    CHECK(z.wet >= 0.7f && z.puddle >= 0.35f);
    WeatherState late;
    late.zone_in();
    run(late, 1, 9.f);
    run(late, 6, 0.2f);
    CHECK(late.wet < 0.1f);
    // A long stall counts as half a second.
    WeatherState stall;
    stall.step(60.f, 6);
    CHECK(std::fabs(stall.wet - 0.5f / 90.f) < 1e-4f);
    // (step 2) Each weather falls its own way: a squall harder, faster and more slanted than rain, thunderstorms between; a
    // blizzard driven, snow gentle. Clear weather: no veil, no storm, the air as it is.
    const WeatherProfile rain = weather_profile(6), squall = weather_profile(7), thunders = weather_profile(15), flakes = weather_profile(12), blizzard = weather_profile(13);
    CHECK(squall.rain >= 1.8f * rain.rain && squall.fall > rain.fall && squall.wind / squall.fall > 2.5f * rain.wind / rain.fall);
    CHECK(thunders.rain > rain.rain && thunders.rain < squall.rain && thunders.wind > rain.wind && thunders.wind < squall.wind);
    CHECK(blizzard.wind > 5.f * flakes.wind && blizzard.haze > 3.f * flakes.haze && flakes.fall < 2.f);
    for (int id : {0, 1, 2, 4, 5, 16, 17}) {
        const WeatherProfile c = weather_profile(id);
        CHECK(c.haze == 0.f && c.storm == 0 && c.mist == 1.f && c.shafts == 1.f && c.air == 1.f);
    }
    // (step 3) Leaves and dust fly in the windy weathers alone, more of both in gales than in wind; no veil, no storm there.
    for (int id = 0; id < 20; ++id) CHECK((weather_profile(id).leaves > 0.f) == (id == 7 || id == 8 || id == 9 || id == 10 || id == 11 || id == 15) && (weather_profile(id).dust > 0.f) == (id >= 8 && id <= 11));
    CHECK(weather_profile(11).leaves > weather_profile(10).leaves && weather_profile(11).dust > weather_profile(10).dust && weather_profile(11).wind > weather_profile(10).wind);
    for (int id = 0; id < 20; ++id) CHECK((weather_profile(id).drift > 0.f) == (id == 8 || id == 9));   // (dust fills the air in its storms alone)
    CHECK(weather_profile(9).drift > weather_profile(8).drift);
    for (int id : {10, 11}) CHECK(weather_profile(id).haze == 0.f && weather_profile(id).storm == 0);
    WeatherState windy, calmed;
    run(windy, 11, 60.f), run(calmed, 1, 60.f);
    CHECK(windy.bend_ours() == 1.f && calmed.bend_ours() == 0.f && calmed.leaves == 0.f && calmed.dust == 0.f && windy.leaves > 0.99f && windy.dust > 0.89f);
    run(windy, 1, 60.f);
    CHECK(windy.bend_ours() == 0.f && windy.leaves == 0.f && windy.dust == 0.f);
    WeatherState soaked;
    run(soaked, 6, 200.f), run(soaked, 11, 5.f);
    CHECK(soaked.dust < 0.1f && soaked.leaves > 0.5f);   // (wet ground gives no dust)
    // The movement stays finite and wrapped over hours, and moves smoothly: no step longer than the speed allows.
    WeatherState m;
    int wraps = 0;
    for (int i = 0; i < 400000; ++i) {
        const double before = m.rain_at[1];
        m.step(1.f / 60.f, i < 200000 ? 7 : 13);
        double moved = m.rain_at[1] - before;
        if (moved < 0.) moved += moves::kMovedWrap, ++wraps;
        CHECK(moved > 0. && moved < 0.3);
        for (int k = 0; k < 3; ++k) CHECK(m.rain_at[k] >= 0. && m.rain_at[k] < moves::kMovedWrap && m.snow_at[k] >= 0. && m.snow_at[k] < moves::kMovedWrap);
        CHECK(std::isfinite(m.wind[0]) && std::hypot(m.wind[0], m.wind[1]) < 14.f && m.clock < 3600. && m.flake_fall <= 3.f && m.drop_fall >= 8.9f);
    }
    CHECK(wraps >= 5);
    CHECK(m.cover == 1.f && m.snow == 1.f && m.rain == 0.f);
    // Nothing shows a wrap: whatever takes the movement gives the same just past it as if it had gone on (the shader's own
    // functions), for many places, hashes and moments either side; a step over it is a frame's step like any other.
    const float P = moves::kMovedWrap;
    uint32_t dice = 12345;
    const auto any = [&](float lo, float hi) { dice = moves::mix(dice + 0x9E3779B9u); return lo + (hi - lo) * moves::unit(dice); };
    const auto close = [](float a, float b, float by) { return std::fabs(a - b) <= by; };
    float widest = 0.f;
    for (int i = 0; i < 200000; ++i) {
        const float a = any(-0.3f, 0.3f), on = P + a, back = a < 0.f ? on : a;   // (what is sent: below the wrap as it is, past it from 0)
        const float kept = a < 0.f ? a : on;                                    // (the same place one wrap away)
        const float eye = any(-900.f, 900.f), h = any(0.f, 1.f), k = any(0.f, 1.f), x = any(-900.f, 900.f), z = any(-900.f, 900.f), y = any(-60.f, 60.f);
        for (const float box : {moves::kRainBoxNear, moves::kRainBoxFar, moves::kSnowBoxNear, moves::kSnowBoxFar}) {
            const bool snowing = box == moves::kSnowBoxNear || box == moves::kSnowBoxFar;
            const float speed = snowing ? moves::speed_snow(k) : moves::speed_rain(k);
            CHECK(speed >= 0.74f && speed <= 1.26f);
            for (const float by : {1.f, speed}) {   // (carried by the wind, and falling)
                float off = std::fabs(moves::in_box(h, back * by, eye, box) - moves::in_box(h, kept * by, eye, box));
                if (off > 0.5f * box) off = box - off;   // (one side of the box is the other)
                CHECK(off < 0.004f);
                widest = off > widest ? off : widest;
            }
        }
        CHECK(close(moves::gust_at(x, z, back, a), moves::gust_at(x, z, kept, a), 2e-3f) && close(moves::gust_at(x, z, a, back), moves::gust_at(x, z, a, kept), 2e-3f));
        CHECK(close(moves::sheet_rain(x - back, y - back, z - back), moves::sheet_rain(x - kept, y - kept, z - kept), 3e-3f));
        CHECK(close(moves::sheet_snow(x - back, y - back, z - back), moves::sheet_snow(x - kept, y - kept, z - kept), 5e-3f));
        CHECK(close(moves::front_at(x, z, back, a), moves::front_at(x, z, kept, a), 6e-3f) && close(moves::front_at(x, z, a, back), moves::front_at(x, z, a, kept), 6e-3f));
        CHECK(close(moves::dust_grain(x - back, z - back), moves::dust_grain(x - kept, z - kept), 5e-3f));
        {   // (what stands in the wind: in its bounds, by the clock over its hour as before it; a taller plant swings slower)
            const double here[3] = {double(back), 0., double(a)}, there[3] = {double(kept), 0., double(a)};
            const float tall = any(0.05f, 28.f), bend = any(0.f, 1.f);
            const double tick = a < 0.f ? double(moves::kClockWrap) + a : double(a), tock = a < 0.f ? double(a) : double(moves::kClockWrap) + a;
            const float sway = weather_sway(x, z, k, here, tick, bend);
            CHECK(sway >= 0.f && sway <= 1.051f * bend && close(sway, weather_sway(x, z, k, there, tock, bend), 8e-3f));
            const WeatherLean l = weather_lean(x, z, k, tall, here, tick, bend), o = weather_lean(x, z, k, tall, there, tock, bend);
            CHECK(close(l.along, o.along, 8e-3f) && close(l.across, o.across, 8e-3f));
            CHECK(l.along >= 0.f && l.along <= 0.61f && l.along <= 0.31f * tall + 1e-4f && std::fabs(l.across) <= 0.35f * (tall < 1.5f ? 0.3f * tall : 0.6f));
            CHECK(moves::swing_rate(tall, k) <= moves::swing_rate(0.5f * tall, k) + 1e-6f && moves::swing_rate(tall, k) > 0.7f && moves::swing_rate(tall, k) < 14.f);
            CHECK(moves::quiver_rate(k) >= 7.5f && moves::quiver_rate(k) <= 13.9f);
        }
        for (int ring = 0; ring < 3; ++ring) for (const bool snowing : {false, true}) {
            const float tall = moves::streak_tall(snowing, uint32_t(ring)), rows = moves::streak_rows(snowing, uint32_t(ring)), speed = snowing ? moves::speed_snow(k) : moves::speed_rain(k);
            const float v = (y - back * speed) / tall + h * 31, w = (y - kept * speed) / tall + h * 31;
            float apart = std::fabs((v - std::floor(v)) - (w - std::floor(w)));
            if (apart > 0.5f) apart = 1.f - apart;
            CHECK(apart < 5e-3f);
            const float in = v - std::floor(v);
            if (in > 0.01f && in < 0.99f) CHECK(moves::streak_row(v, rows) == moves::streak_row(w, rows));
            CHECK(moves::streak_row(v, rows) >= 0 && float(moves::streak_row(v, rows)) < rows);
            CHECK(std::fabs(rows * tall - 144.f) < 1e-3f);
        }
        // ... and the clock: a flake's sway and tumble and a splash's life go on over the hour.
        const float t = any(-0.05f, 0.05f), hour = moves::kClockWrap, now = t < 0.f ? hour + t : t, gone = t < 0.f ? t : hour + t;
        for (const float over : {1.f, 2.3f, 1.7f, 0.8f}) CHECK(close(std::sin(now * moves::sway_rate(k) * over + h), std::sin(gone * moves::sway_rate(k) * over + h), 4e-3f));
        CHECK(close(std::sin(now * moves::tumble_rate(k) + h), std::sin(gone * moves::tumble_rate(k) + h), 1e-2f));   // (21,600 radians in a float: a thousandth of its size)
        CHECK(moves::sway_rate(k) >= 0.69f && moves::sway_rate(k) <= 1.81f && moves::tumble_rate(k) >= 1.99f && moves::tumble_rate(k) <= 6.01f);
        const uint32_t lives = moves::splash_lives(k);
        const auto life = [&](float at, uint32_t &again, float &f) { const float time = at * (float(lives) / hour) + h; again = uint32_t(std::floor(time)) % lives; f = time - std::floor(time); };
        if (t < 0.f) continue;
        uint32_t one = 0, other = 0;
        float f1 = 0.f, f2 = 0.f;
        life(t, one, f1), life(hour + t, other, f2);
        if (f1 > 0.01f && f1 < 0.99f) CHECK(one == other && close(f1, f2, 5e-3f));
    }
    std::printf("weather-state: the most a drop shifts over a wrap: %.5f units\n", double(widest));
    // Entering a zone in the rain or snow: at once at full; a weather that starts later comes in over seconds, and the
    // game's own is covered only from half of it until the last of ours.
    WeatherState in;
    in.zone_in();
    in.step(1.f / 60.f, 7);
    CHECK(in.rain == 1.f && in.covers(1) && !in.covers(2) && in.haze > 0.7f && in.fall == weather_profile(7).fall);
    in.zone_in();
    CHECK(!in.covers(1));
    in.step(1.f / 60.f, 12);
    CHECK(in.snow == weather_profile(12).snow && in.covers(2) && !in.covers(1));
    WeatherState comes;
    run(comes, 1, 20.f);
    float since = 0.f;
    while (!comes.covers(1) && since < 10.f) { CHECK(comes.rain < 0.275f); comes.step(1.f / 60.f, 6); since += 1.f / 60.f; }
    CHECK(comes.rain >= 0.275f && comes.rain < 0.325f && since > 0.5f && since < 1.5f);
    while (comes.rain > 0.f) { CHECK(comes.covers(1)); comes.step(1.f / 60.f, 1); }
    CHECK(!comes.covers(1) && !comes.covers(0) && !comes.covers(3));
    // The game's own is dropped only while the weather runs (this picture or the last) and ours was drawn a moment ago.
    CHECK(weather_hides(true, 5000, 4990, true) && weather_hides(true, 5000, 4751, true));
    CHECK(!weather_hides(false, 5000, 4990, true));       // (our light stopped: look or ray tracing off, helper gone)
    CHECK(!weather_hides(true, 5000, 4750, true));       // (the helper draws none any more)
    CHECK(!weather_hides(true, 5000, 0, true));   // (never drawn)
    CHECK(!weather_hides(true, 5000, 4990, false));
    // Lightning: only in a storm; never more than two of ours begun in any second, and with one of the game's own (asked:
    // at random, 1 to 40 s apart, each lasting a few frames) never more than three in all, ours none within a second after
    // it; strikes 4 s apart at least; a flash up fast and never past 1; bolts only with a seed, each its own.
    WeatherLightning calm;
    for (int i = 0; i < 60000; ++i) { calm.step(1.f / 60.f, 0); CHECK(calm.flash == 0.f && calm.bolt == 0.f); }
    for (int storm : {1, 2}) for (int asked : {0, 1, 2}) for (const float rate : {30.f, 60.f, 144.f}) {
        WeatherLightning l;
        l.seed(uint32_t(17 + storm + 10 * asked));
        std::vector<float> begun, games;
        float game = 3.f, last = -100.f;
        uint32_t seed = 0, bolts = 0;
        float was = 0.f, start = 0.f, brightest = 0.f, lit = 0.f, low = 1.f;
        bool rising = false;
        for (float t = 0.f; t < 1200.f; t += 1.f / rate) {
            l.step(1.f / rate, storm);
            if (asked && t >= game) {
                if (games.empty() || t - last > 0.2f) games.push_back(t);
                l.game_flash(), last = t;
                if (t >= game + 0.1f) game = t + any(1.f, asked == 1 ? 8.f : 40.f);
            }
            CHECK(l.flash >= 0.f && l.flash <= 1.f && l.bolt >= 0.f && l.bolt <= 1.f && (l.bolt == 0.f || l.bolt_seed != 0));
            if (l.bolt > 0.f && l.bolt_seed != seed) seed = l.bolt_seed, ++bolts;
            // (a flash: a rise of over a tenth from the lowest since the last one)
            if (l.flash <= low) low = l.flash, start = t, rising = false;   // (start: the frame before its rise)
            if (!rising && l.flash > low + 0.1f) { begun.push_back(t); rising = true; CHECK(!asked || start <= last + 1e-4f || start - last > 1.f); }
            if (l.flash < was) low = rising ? l.flash : low, rising = rising && l.flash > 0.6f * brightest;
            brightest = l.flash > was ? l.flash : brightest;
            if (l.flash > 0.f) lit += 1.f / rate;
            was = l.flash;
        }
        CHECK(begun.size() > (asked == 1 ? 10u : 30u) && bolts > (asked == 1 ? 1u : 5u) && lit < 0.35f * 1200.f);
        for (size_t i = 0; i + 2 < begun.size(); ++i) CHECK(begun[i + 2] - begun[i] > 1.f);
        std::vector<float> all = begun;
        all.insert(all.end(), games.begin(), games.end());
        std::sort(all.begin(), all.end());
        for (size_t i = 0; i + 3 < all.size(); ++i) CHECK(all[i + 3] - all[i] > 1.f);
        CHECK(!asked || games.size() > 20);
    }
    // The game's own hidden under ours: ours still wait out the second after its last one, then strike as if it never had.
    WeatherLightning hidden;
    hidden.seed(5);
    int strikes = 0, two = 0;
    float before = -10.f;
    bool dark = true;
    for (float t = 0.f; t < 600.f; t += 1.f / 60.f) {
        if (t < 60.f && std::fmod(t, 3.33f) < 1.f / 60.f) hidden.game_flash(); else if (t >= 60.f) hidden.game_hidden();
        hidden.step(1.f / 60.f, 2);
        if (t >= 60.f && dark && hidden.flash > 0.3f) { ++strikes; if (t - before < 1.6f) ++two; before = t; }
        dark = hidden.flash < 0.1f;
    }
    CHECK(strikes > 30 && two > 5);
    // Frames without the weather in the middle of a flash: what stood is gone, no second rise.
    WeatherLightning broken;
    for (int i = 0; i < 6000 && broken.flash < 0.3f; ++i) broken.step(1.f / 60.f, 2);
    CHECK(broken.flash >= 0.3f);
    broken.cut();
    for (int i = 0; i < 200; ++i) { broken.step(1.f / 60.f, 2); CHECK(broken.flash == 0.f && broken.bolt == 0.f); }
    // A new zone has no flash left standing.
    WeatherState f;
    for (int i = 0; i < 6000 && f.lightning.flash < 0.3f; ++i) f.step(1.f / 60.f, 15);
    CHECK(f.lightning.flash >= 0.3f);
    f.zone_in();
    CHECK(f.lightning.flash == 0.f && f.lightning.bolt == 0.f && f.rain == 0.f && f.storm == 0);
    f.step(1.f / 60.f, 1);
    CHECK(f.lightning.flash == 0.f && f.lightning.bolt == 0.f);
    // The game's own weather pictures by name (Jugner Forest's, Beaucedine's): its rain, snow and lightning, never its
    // clouds, sun, moon, stars or blown snow.
    const auto tag = [](const char *s) { return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24; };
    for (const char *leaf : {"rai1", "rai5", "~1ra", "~1r1", "~1r6", "ham1", "hamo", "~1h0"}) CHECK(weather_picture(tag("rain"), tag(leaf)) == 1);
    for (const char *leaf : {"~1r4", "~1h2"}) CHECK(weather_picture(tag("squl"), tag(leaf)) == 1);
    for (const char *leaf : {"snw0", "sn15", "snow", "~1sn", "~101", "~111"}) CHECK(weather_picture(tag("snow"), tag(leaf)) == 2);
    for (const char *leaf : {"snb1", "snt8", "~1s1", "snw2"}) CHECK(weather_picture(tag("bliz"), tag(leaf)) == 2);
    for (const char *leaf : {"lig1", "thd1", "thd2"}) CHECK(weather_picture(tag("thdr"), tag(leaf)) == 3);
    for (const char *folder : {"rain", "squl", "snow", "bliz", "thdr"})
        for (const char *leaf : {"cld1", "~4cl", "~1cl", "sun0", "lf01", "moon", "kasa", "star", "pole", "sta1", "smok", "~1m0"}) CHECK(weather_picture(tag(folder), tag(leaf)) == 0);
    for (const char *leaf : {"smok", "~1m0"}) CHECK(weather_smoke(tag("bliz"), tag(leaf)) && weather_smoke(tag("snow"), tag(leaf)) && !weather_smoke(tag("rain"), tag(leaf)));
    for (const char *leaf : {"cld1", "~4cl", "~1cl", "sun0", "lf01", "moon", "kasa", "star", "pole", "sta1"}) CHECK(!weather_smoke(tag("bliz"), tag(leaf)));
    CHECK(weather_left(0.f) == 0.f && weather_left(0.1f) == 0.4f && weather_left(0.25f) == 1.f && weather_left(1.f) == 1.f);
    CHECK(weather_picture(tag("suny"), tag("rai1")) == 0 && weather_picture(tag("rain"), 0) == 0);
    // (step 4) What the weather leaves on a body: a squall soaks it in 150 s, rain not wholly; dry in 240 s; frost needs
    // 200 s, melts in 200 and leaves it damp; sand comes off in 240 s, or in 45 in the rain; nothing gathers under a roof.
    {
        const auto body = [](WeatherState &s, int id, float seconds, float open) { for (float t = 0.f; t < seconds; t += 0.1f) s.step(0.1f, id, open); };
        WeatherState a, b, c, d;
        body(a, 7, 75.f, 1.f);
        CHECK(a.body.wet > 0.45f && a.body.wet < 0.55f);   // (halfway there after half the time)
        body(a, 7, 80.f, 1.f), body(b, 6, 300.f, 1.f), body(c, 7, 200.f, 0.f);
        CHECK(a.body.wet == 1.f && b.body.wet > 0.8f && b.body.wet < 0.9f && c.body.wet == 0.f && c.others.wet == 1.f);
        body(a, 0, 120.f, 1.f);
        CHECK(std::fabs(a.body.wet - 0.5f) < 0.02f);
        body(a, 0, 122.f, 1.f);
        CHECK(a.body.wet == 0.f);
        body(d, 12, 300.f, 1.f);
        const float dusting = d.body.frost;
        CHECK(dusting > 0.65f && dusting < 0.75f && d.body.wet == 0.f && d.body.sand == 0.f);
        body(d, 13, 200.f, 1.f);
        CHECK(d.body.frost == 1.f);
        body(d, 13, 75.f, 0.f);
        CHECK(std::fabs(d.body.frost - 0.75f) < 0.02f);
        body(d, 1, 155.f, 1.f);
        CHECK(d.body.frost == 0.f && d.body.wet > 0.05f && d.body.wet <= 0.6f);
        WeatherState w;
        body(w, 7, 160.f, 1.f), body(w, 13, 210.f, 1.f);   // (soaked, then out in the snow: the water freezes dry)
        CHECK(w.body.frost == 1.f && w.body.wet < 0.4f);
        WeatherState e;
        body(e, 9, 210.f, 1.f);
        CHECK(e.body.sand == 1.f && e.body.wet == 0.f && e.body.frost == 0.f);
        WeatherState f = e;
        body(e, 0, 120.f, 1.f), body(f, 7, 50.f, 1.f);
        CHECK(std::fabs(e.body.sand - 0.5f) < 0.02f && f.body.sand == 0.f && f.body.wet > 0.25f);
        for (int id : {0, 1, 3, 10, 11, 16, 19}) { WeatherState g; body(g, id, 60.f, 1.f); CHECK(g.body.wet == 0.f && g.body.frost == 0.f && g.body.sand == 0.f); }
        // Each time it begins on a clean body a new turn (another pattern), never while anything still lies on it.
        WeatherState t;
        CHECK(t.body.turn == 0);
        body(t, 13, 60.f, 1.f), body(t, 0, 10.f, 1.f), body(t, 13, 60.f, 1.f), body(t, 7, 60.f, 1.f);
        CHECK(t.body.turn == 1);
        body(t, 0, 600.f, 1.f), body(t, 9, 10.f, 1.f);
        CHECK(t.body.turn == 2);
        const uint32_t before_zone = t.others.turn;
        t.zone_in();
        CHECK(t.others.turn == before_zone + 1 && t.body.turn == 2);
        // A new zone: whoever stands there has been out in it already, the player comes as they were.
        WeatherState h;
        h.zone_in(), h.step(0.1f, 13);
        CHECK(h.others.frost == 1.f && h.body.frost < 0.01f);
        body(h, 13, 210.f, 1.f), h.zone_in();
        CHECK(h.body.frost == 1.f && h.others.frost == 0.f);
        // Three bytes in a float, whole.
        WeatherCoat k;
        k.wet = 1.f, k.frost = 0.5f, k.sand = 1.f;
        CHECK(uint32_t(k.packed(1.f, 1.f, 1.f)) == (255u | 128u << 8 | 255u << 16) && uint32_t(k.packed(0.f, 0.f, 1.f)) == 255u << 16 && k.packed(0.f, 0.f, 0.f) == 0.f);
    }
    std::printf("weather-state: %u checks passed\n", checks);
    return 0;
}
