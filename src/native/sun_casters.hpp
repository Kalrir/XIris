#pragma once
// Which of a frame's casters go to the sun's helper, apart
// from D3D12 so it can be tested offline (tests/sun-casters-test.cpp); RtAssets::publish_sun uses it.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace xi12::native {
// Keeps every opaque caster and, in what is left of `cap`, the cut-outs nearest first (`distance`, `cutout`); with more
// opaque casters than `cap` (never seen in a census), only the nearest of those. The kept ones stay in their order, so
// a camera move alone does not reorder them. Returns how many were left out; when all fit, nothing is compared or
// moved. `scratch`: the caller's, kept between frames.
template <class Caster> size_t keep_sun_casters(std::vector<Caster> &casters, size_t cap, std::vector<float> &scratch) {
    size_t opaque = 0;
    for (const Caster &c : casters) opaque += !c.cutout;
    const bool over = opaque > cap;   // the contenders for the room: the cut-outs, or the opaque ones when over
    const size_t room = over ? cap : cap - opaque, contenders = over ? opaque : casters.size() - opaque;
    if (contenders <= room) return 0;
    // The room-th nearest contender's distance: the nearer ones stay, and of those at that very distance as many as fit.
    float limit = 0;
    size_t ties = 0;
    if (room) {
        scratch.clear();
        for (const Caster &c : casters)
            if (c.cutout != over) scratch.push_back(c.distance);
        std::nth_element(scratch.begin(), scratch.begin() + ptrdiff_t(room - 1), scratch.end());
        limit = scratch[room - 1];
        ties = room - size_t(std::count_if(scratch.begin(), scratch.begin() + ptrdiff_t(room - 1), [&](float d) { return d < limit; }));
    }
    size_t kept = 0;
    for (size_t i = 0; i < casters.size(); ++i) {
        const Caster &c = casters[i];
        bool keep = !over;   // a non-contender: an opaque caster, unless they are the contenders
        if (c.cutout != over) {
            keep = room && (c.distance < limit || (c.distance == limit && ties));
            if (keep && c.distance == limit) --ties;
        }
        if (keep) casters[kept++] = c;
    }
    const size_t left = casters.size() - kept;
    casters.erase(casters.begin() + ptrdiff_t(kept), casters.end());
    return left;
}
// Which records of a frame of casters must be written again into the shared slot it goes in. A slot keeps what was last
// written into it (the helper only reads it), so a record whose every input is as it was then is there already. Those
// inputs: the piece itself (its world matrix, which stands while the list of pieces does, and is taken as changed every
// frame for one the game re-reads every frame), its shape's number, its flags (turned faces, what the water does not
// mirror), its pose, and its area's light. A record's place in the frame counts too: records are compared place by place.
class SunRecords {
  public:
    struct Fed {
        const void *piece = nullptr;
        uint32_t serial = 0, flags = 0, pose = 0, fill = 0, fill_light = 0;
        bool operator==(const Fed &o) const {
            return piece == o.piece && serial == o.serial && flags == o.flags && pose == o.pose && fill == o.fill && fill_light == o.fill_light;
        }
    };
    // Other slots, or another reader of them: nothing in them is known.
    void forget() { records_.clear(); written_.clear(); }
    // Room for a frame's records, before its slot is taken: nothing between begin and end asks for memory.
    void reserve(size_t count, size_t slots) {
        records_.reserve(count);
        if (written_.size() < slots) written_.resize(slots);
    }
    // A frame into `slot`; `pieces`: the version of the list its pieces are of.
    void begin(size_t slot, uint64_t pieces) { ++frame_; slot_ = slot; same_ = pieces == pieces_; pieces_ = pieces; }
    // Its next record in order (`n`: 0, 1 ...), made from `now`; `moves`: the game re-reads the piece every frame. True: write it.
    bool write(size_t n, const Fed &now, bool moves) {
        if (n >= records_.size()) records_.push_back({now, frame_});
        else if (moves || !same_ || !(records_[n].fed == now)) records_[n] = {now, frame_};
        return records_[n].changed > written_[slot_];
    }
    // All of them given: the slot holds this frame.
    void end(size_t count) { records_.resize(count); written_[slot_] = frame_; }

  private:
    struct Record { Fed fed; uint64_t changed = 0; };   // changed: the last frame its inputs were others than the frame before
    std::vector<Record> records_;
    std::vector<uint64_t> written_;   // per slot: the frame it holds (0: unknown)
    uint64_t frame_ = 0, pieces_ = 0;
    size_t slot_ = 0;
    bool same_ = false;
};
} // namespace xi12::native
