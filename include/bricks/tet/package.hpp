#pragma once

#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet {

/**
 * @brief One game version: device classes, their adapters and the shared state.
 *
 * Names no devices; a setup assigns classes to devices. Produced by `ts/build.mjs`.
 *
 * Wire format, little endian: 'G', u8 version, str16 name, u32 revision, u8 paused events, str32 schema,
 * u16 classes x {str16 name, u16 choices x {str16 name, u16 allowed x str16}},
 * u16 bundles x {str16 class, str16 hardware, str32 code}. strN is a uN length
 * followed by that many bytes.
 */
struct Package {
    /**
     * @brief What happens to events made during a pause by a device that had not heard of it.
     */
    enum class PausedEvents : std::uint8_t {
        Keep = 0,
        Discard = 1,
    };

    /**
     * @brief Per-device value a class declares with `configuredChoice`.
     */
    struct Choice {
        std::string name;
        std::vector<std::string> allowed;

        bool operator==(const Choice&) const = default;
    };

    /**
     * @brief Device class descriptor, for offering valid assignments.
     */
    struct Class {
        std::string name;
        std::vector<Choice> choices;
    };

    /**
     * @brief A class bundled with its adapter for one hardware type.
     */
    struct Bundle {
        std::string class_name;
        std::string hardware;
        std::string code; ///< ES module importing `tet`, the firmware runtime.
    };

    std::string name;           ///< Stable across versions.
    std::uint32_t revision = 0; ///< Increases per version of the same name.
    PausedEvents paused_events = PausedEvents::Discard;
    std::string schema; ///< State definition, as passed to `defineState`.
    std::vector<Class> classes;
    std::vector<Bundle> bundles;

    /**
     * @brief Find the bundle running a class on a hardware type.
     * @throws std::runtime_error If the class has no adapter for that hardware.
     */
    const Bundle& bundle(std::string_view class_name, std::string_view hardware) const {
        const auto it = std::find_if(bundles.begin(), bundles.end(), [&](const Bundle& b) {
            return b.class_name == class_name && b.hardware == hardware;
        });

        if (it == bundles.end())
            throw std::runtime_error("class " + std::string(class_name) + " has no adapter for " +
                                     std::string(hardware));

        return *it;
    }
};

namespace detail {

constexpr std::uint8_t package_magic = 'G';
constexpr std::uint8_t package_version = 1;

} // namespace detail

/**
 * @brief Parse and validate a game package.
 * @throws std::runtime_error If the bytes are malformed or inconsistent.
 */
inline Package decode_package(std::span<const std::uint8_t> bytes) {
    detail::Reader in{bytes};

    if (in.get(1) != detail::package_magic || in.get(1) != detail::package_version)
        throw std::runtime_error("unsupported Tet package");

    Package out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));

    const auto paused_events = in.get(1);

    if (paused_events > static_cast<std::uint8_t>(Package::PausedEvents::Discard))
        throw std::runtime_error("invalid package paused events");

    out.paused_events = static_cast<Package::PausedEvents>(paused_events);
    out.schema = in.get_string(4);

    const auto class_count = in.get(2);

    for (std::uint64_t i = 0; i < class_count; ++i) {
        Package::Class type{in.get_string(2), {}};
        const auto choice_count = in.get(2);

        for (std::uint64_t j = 0; j < choice_count; ++j) {
            Package::Choice choice{in.get_string(2), {}};
            const auto allowed_count = in.get(2);

            for (std::uint64_t k = 0; k < allowed_count; ++k)
                choice.allowed.push_back(in.get_string(2));

            if (choice.allowed.empty())
                throw std::runtime_error("package choice without values");

            type.choices.push_back(std::move(choice));
        }

        const auto duplicate = std::any_of(out.classes.begin(), out.classes.end(),
                                           [&](const Package::Class& c) { return c.name == type.name; });

        if (duplicate)
            throw std::runtime_error("duplicate package class");

        out.classes.push_back(std::move(type));
    }

    const auto bundle_count = in.get(2);

    for (std::uint64_t i = 0; i < bundle_count; ++i) {
        Package::Bundle bundle{in.get_string(2), in.get_string(2), in.get_string(4)};

        const auto known = std::any_of(out.classes.begin(), out.classes.end(),
                                       [&](const Package::Class& c) { return c.name == bundle.class_name; });

        if (!known)
            throw std::runtime_error("package bundle for unknown class");

        const auto duplicate = std::any_of(out.bundles.begin(), out.bundles.end(), [&](const Package::Bundle& b) {
            return b.class_name == bundle.class_name && b.hardware == bundle.hardware;
        });

        if (duplicate)
            throw std::runtime_error("duplicate package bundle");

        out.bundles.push_back(std::move(bundle));
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in Tet package");

    return out;
}

} // namespace bricks::tet
