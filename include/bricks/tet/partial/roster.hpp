#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/run.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief The setup as the state carrier reads it, under either kind of root: residents by their 6-byte id, their MAC
 * (tet/docs/neighborhood-interactions.md#the-6-byte-id), and the neighborhood fields of each one's class.
 */
class Roster final : public StateCarrier::Directory {
  public:
    using Game = bayou::SessionGame;

    Roster(const Setup& setup, const PackageIndex* index) {
        std::vector<const Setup::Entry*> entries;

        for (const auto& entry : setup.entries)
            entries.push_back(&entry);

        std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });

        for (const auto* entry : entries)
            m_owners.push_back({.mac = entry->mac,
                                .class_name = entry->class_name,
                                .class_index = index ? index->find_class(entry->class_name) : std::nullopt});
    }

    std::optional<DeviceId> owner(std::uint64_t mac) const override {
        return find(mac) ? std::optional(mac) : std::nullopt;
    }

    std::optional<std::size_t> class_of(DeviceId owner) const override {
        const auto* entry = find(owner);
        return entry ? entry->class_index : std::nullopt;
    }

    std::optional<std::uint32_t> neighborhood_code(DeviceId owner, std::uint8_t index) const override {
        const auto* entry = find(owner);

        if (!entry)
            return std::nullopt;

        const auto& name = entry->class_name;

        for (const auto& field : m_fields) {
            if (field.class_name == name && field.index == index)
                return field.code;
        }

        return std::nullopt;
    }

    std::uint32_t neighborhood_min(std::uint32_t code) const override {
        for (const auto& field : m_fields) {
            if (field.code == code)
                return field.min;
        }

        return 0;
    }

    bool knows(const std::string& class_name) const {
        return std::any_of(m_learned.begin(), m_learned.end(),
                           [&](const std::string& name) { return name == class_name; });
    }

    /// Records which state words of `class_name` are neighborhood values, as its devices advertise them: its scalar
    /// neighborhood fields and, under a partial root, its neighborhood LVars' own components.
    void learn(const std::string& class_name, const Game& game) {
        if (knows(class_name))
            return;

        m_learned.push_back(class_name);

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            const auto field = game.field(i);

            if (field.scope == bayou::FieldScope::Neighborhood)
                m_fields.push_back({.class_name = class_name, .index = i, .code = field.code, .min = field.min});
        }

        for (std::size_t i = 0; i < game.component_count(); ++i) {
            const auto code = game.component(i).code;

            for (std::size_t t = 0; t < game.target_count(); ++t) {
                if (game.target(t).code == code && game.target(t).scope == bayou::FieldScope::Neighborhood)
                    m_fields.push_back(
                        {.class_name = class_name, .index = game.field_count() + i, .code = code, .min = 0});
            }
        }
    }

    /**
     * Learns the neighborhood fields of every other class that class `own` hears, one engine at a time, so that their
     * advertisements can be read. A class it does not hear is never loaded.
     */
    void learn_heard(const PackageIndex& index, const PackageCode& code, std::size_t own) {
        for (const auto& heard : index.classes[own].hears) {
            const auto& name = index.classes[heard.class_index].name;

            if (heard.class_index == own || knows(name))
                continue;

            const auto game = bayou::load_class<Game>(index, code, heard.class_index, std::nullopt, Game::arena_bytes);
            learn(name, *game);
        }
    }

  private:
    struct Owner {
        DeviceId mac;
        std::string class_name;
        std::optional<std::size_t> class_index;
    };

    struct Field {
        std::string class_name;
        std::size_t index;
        std::uint32_t code;
        std::uint32_t min;
    };

    std::vector<Owner> m_owners;
    std::vector<Field> m_fields;
    std::vector<std::string> m_learned;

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
