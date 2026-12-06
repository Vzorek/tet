#pragma once

#include "bricks/tet/bayou/game.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace bricks::tet::test {

/// A hand-written test game's layout: each field a u32 at four times its index.
template <std::size_t Fields>
inline constexpr auto u32_layout = [] {
    std::array<bayou::Placement, Fields> layout{};
    for (std::size_t field = 0; field < Fields; ++field)
        layout[field] = {.offset = static_cast<std::uint8_t>(4 * field), .width = 4};

    return layout;
}();

/// The state holding `values` at `u32_layout`.
template <std::size_t Fields> constexpr auto u32_state(const typename bayou::Game<Fields>::Values& values) {
    return *bayou::Game<Fields>::pack(values, u32_layout<Fields>);
}

} // namespace bricks::tet::test
