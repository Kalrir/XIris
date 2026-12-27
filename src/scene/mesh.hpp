#pragma once
#include "protocol.hpp"
#include <array>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace xi12::scene {
struct PoseData {
    std::vector<float> matrices;
    std::array<float, 3> position{};   // (the inspection build's parity log)
};
} // namespace xi12::scene
