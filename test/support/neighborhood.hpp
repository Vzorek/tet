#pragma once

#include "bricks/tet/partial/neighborhood.hpp"

namespace bricks::tet::test {

/// The max or sum of neighborhood field `code` over every neighbor present at `now`.
inline std::uint32_t heard_by(const partial::Neighborhood& neighborhood, bayou::Observation kind, std::uint32_t code,
                              std::uint64_t now) {
    return neighborhood.aggregate(kind, code, [&](const auto& neighbor) { return neighborhood.present(neighbor, now); });
}

} // namespace bricks::tet::test
