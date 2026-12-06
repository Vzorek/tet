#pragma once

#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/run.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief The setup as the state carrier reads it, under either kind of root: residents by their 6-byte id, their MAC
 * (tet/docs/neighborhood-interactions.md#the-6-byte-id), and the class each one plays.
 */
class Roster final : public StateCarrier::Directory {
  public:
    Roster(const Setup& setup, const PackageIndex* index) {
        for (const auto& entry : setup.entries)
            m_owners.push_back({.mac = entry.mac, .class_index = index ? index->find_class(entry.class_name) : std::nullopt});

        std::sort(m_owners.begin(), m_owners.end(), [](const auto& a, const auto& b) { return a.mac < b.mac; });
    }

    bool has(std::uint64_t mac) const override {
        return find(mac) != nullptr;
    }

    std::optional<std::size_t> class_of(DeviceId owner) const override {
        const auto* entry = find(owner);
        return entry ? entry->class_index : std::nullopt;
    }

  private:
    struct Owner {
        DeviceId mac;
        std::optional<std::size_t> class_index;
    };

    std::vector<Owner> m_owners;

    /// The setup entry of the resident `mac`, by binary search of the entries sorted by MAC.
    const Owner* find(DeviceId mac) const {
        const auto at = std::lower_bound(m_owners.begin(), m_owners.end(), mac,
                                         [](const Owner& entry, DeviceId key) { return entry.mac < key; });
        return at != m_owners.end() && at->mac == mac ? &*at : nullptr;
    }
};

/**
 * What the device with MAC `mac` and device type `device_type`, playing class `own`, advertises and hears, from the
 * package, its neighbor table sized from the setup.
 * @throws HardError With `Error::Setup` if the table outgrows `device_limits::neighborhood_bytes`.
 */
inline StateCarrier::Plan carrier_plan(const PackageIndex& index, std::size_t own, const Setup& setup,
                                       std::uint64_t mac, std::string_view device_type) {
    const auto& advertises = index.classes[own].advertises;
    StateCarrier::Plan plan{.advertise_ms = advertises ? advertises->period_ms : 0,
                            .neighbors = neighborhood_plan(index, own, setup, mac, device_type)};

    if (!fits(plan.neighbors))
        throw HardError(Error::Setup, "the neighbor table of " + std::to_string(plan.neighbors.capacity) +
                                          " devices outgrows this device's RAM budget");

    return plan;
}

} // namespace bricks::tet::partial
