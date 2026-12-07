#pragma once

#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/run_control.hpp"

#include <cstdint>
#include <optional>

namespace bricks::tet::partial {

/**
 * @brief The run's members as the state carrier reads them, under either kind of root: residents by their 6-byte id,
 * their MAC (tet/docs/neighborhood-interactions.md#the-6-byte-id), and the class each one declared when it joined. It
 * reads the register, so a device that joins mid-run is known at once.
 */
class Roster final : public StateCarrier::Directory {
  public:
    explicit Roster(const Register& control) : m_control(control) {}

    bool has(std::uint64_t mac) const override {
        return m_control.member(mac) != nullptr;
    }

    std::optional<std::size_t> class_of(DeviceId owner) const override {
        const auto* member = m_control.member(owner);
        return member ? std::optional<std::size_t>(member->class_index) : std::nullopt;
    }

  private:
    const Register& m_control;
};

/// What a device of type `device_type`, playing class `own`, advertises and hears, from the package.
inline StateCarrier::Plan carrier_plan(const PackageIndex& index, std::size_t own, std::string_view device_type) {
    const auto& advertises = index.classes[own].advertises;
    return {.advertise_ms = advertises ? advertises->period_ms : 0,
            .neighbors = neighborhood_plan(index, own, device_type)};
}

} // namespace bricks::tet::partial
