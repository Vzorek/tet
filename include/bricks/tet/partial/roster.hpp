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
 * @brief The setup as the state carrier reads it, under either kind of root: owners by MAC, and the neighborhood
 * fields of each owner's class.
 *
 * Owner ids are positions by MAC plus two, as the histories of a game with a full root number them.
 */
class Roster final : public StateCarrier::Directory {
  public:
    using Game = bayou::SessionGame;

    Roster(const Setup& setup, const PackageIndex* index) {
        std::vector<const Setup::Entry*> entries;

        for (const auto& entry : setup.entries)
            entries.push_back(&entry);

        std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });

        for (std::size_t i = 0; i < entries.size(); ++i)
            m_owners.push_back({.mac = entries[i]->mac,
                                .owner = static_cast<std::uint32_t>(i + 2),
                                .class_name = entries[i]->class_name,
                                .class_index = index ? index->find_class(entries[i]->class_name) : std::nullopt});
    }

    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        for (const auto& entry : m_owners) {
            if (entry.mac == mac)
                return entry.owner;
        }

        return std::nullopt;
    }

    std::optional<std::size_t> class_of(std::uint32_t owner) const override {
        if (owner < 2 || owner - 2 >= m_owners.size())
            return std::nullopt;

        return m_owners[owner - 2].class_index;
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t owner, std::uint8_t index) const override {
        if (owner < 2 || owner - 2 >= m_owners.size())
            return std::nullopt;

        const auto& name = m_owners[owner - 2].class_name;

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
        std::uint64_t mac;
        std::uint32_t owner;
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
