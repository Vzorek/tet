#pragma once

#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <cstdint>
#include <optional>

namespace bricks::tet::partial {

/// What a device of type `device_type`, playing class `own`, advertises and hears, from the package.
inline StateCarrier::Plan carrier_plan(const PackageIndex& index, std::size_t own, std::string_view device_type) {
    const auto& advertises = index.classes[own].advertises;
    return {.class_index = static_cast<std::uint8_t>(own),
            .advertise_ms = advertises ? advertises->period_ms : 0,
            .neighbors = neighborhood_plan(index, own, device_type)};
}

} // namespace bricks::tet::partial
