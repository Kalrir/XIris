#pragma once
// Which zone this is, and the zones that go by a rule of their own: asked here by the renderer and the panel alike.
namespace xi12::native {
// `number`: the zone's own number (as its name, its lamps and its settings go by it), -1 where it has none or it is not
// known. `room`: a Mog House's room, either floor.
struct ZoneHere { int number = -1; bool room = false; };
// From the number the game gives it (ZoneLightKind::zone). It numbers a zone from 256 up by its file, 700 and more, and
// keeps 256 to 699 for the Mog Houses' rooms (Jeuno's 256, San d'Oria's 257 or 289, second floors 615 to 618): those are
// no zone and have no number here, or Jeuno's room is taken for Western Adoulin. The other rooms have a number no zone goes
// by: Aht Urhgan's 214, and in the past Bastok's 199 and Windurst's 219, which have lamps listed under it, and San d'Oria's 745.
constexpr ZoneHere zone_here(int game) {
    if (game < 0) return {};
    if ((game >= 256 && game < 700) || game == 745) return {-1, true};
    return {game >= 700 ? game - 444 : game, game == 199 || game == 214 || game == 219};
}
// The exceptions, one row a zone. `open`: the game's files give it a fixed light, a cave's, but it is open ground under the
// game's sky: no cave to the renderer, not under Caves & Indoors in the panel. `dry`: the game marks water in it that it
// never draws (the Hall of the Gods' floor, 1.6 units up): none of ours there.
struct ZoneRule { int zone; bool open, dry; };
inline constexpr ZoneRule kZoneRules[]{
    {33, true, false},   // Al'Taieu
    {251, false, true},   // Hall of the Gods
};
constexpr ZoneRule zone_rule(int zone) {
    for (const ZoneRule &r : kZoneRules) if (r.zone == zone) return r;
    return {zone, false, false};
}
}
