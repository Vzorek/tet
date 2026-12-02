#pragma once

#include "bricks/tet/wire.hpp"
#include "bricks/tet/root_type.hpp"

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
 * Names no devices; a setup assigns classes to devices. Produced by the runtime package builder.
 *
 * Version 2 wire format, little endian: 'G', u8 version, str16 name, u32 revision, u8 paused events,
 * u8 root requirement, str32 schema,
 * u16 classes x {str16 name, u16 choices x {str16 name, u16 allowed x str16}},
 * u16 bundles x {str16 class, str16 hardware, str32 code}. strN is a uN length
 * followed by that many bytes. Version 3 inserts a u8 execution ABI after the
 * root requirement (0 = legacy, 1 = runtime Bayou JS). Versions 1 and 2 remain supported.
 */
struct Package {
    enum class Execution : std::uint8_t { Legacy = 0, BayouJs = 1 };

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
    RootType required_root = RootType::Mini; ///< Version 1 packages default to mini.
    Execution execution = Execution::Legacy; ///< Version 3: select the native runtime binding ABI.
    std::string schema;                      ///< State definition, as passed to `defineState`.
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
constexpr std::uint8_t package_version = 2;
constexpr std::uint8_t runtime_package_version = 3;

} // namespace detail

/**
 * @brief Parse and validate a game package.
 * @throws std::runtime_error If the bytes are malformed or inconsistent.
 */
inline Package decode_package(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != detail::package_magic)
        throw std::runtime_error("unsupported Tet package");

    const auto version = in.get(1);
    if (version < 1 || version > detail::runtime_package_version)
        throw std::runtime_error("unsupported Tet package");

    Package out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));

    const auto paused_events = in.get(1);

    if (paused_events > static_cast<std::uint8_t>(Package::PausedEvents::Discard))
        throw std::runtime_error("invalid package paused events");

    out.paused_events = static_cast<Package::PausedEvents>(paused_events);
    if (version >= 2) {
        const auto root = in.get(1);
        if (root > static_cast<std::uint8_t>(RootType::Full))
            throw std::runtime_error("invalid package root requirement");

        out.required_root = static_cast<RootType>(root);
    }

    if (version >= 3) {
        const auto execution = in.get(1);
        if (execution > static_cast<std::uint8_t>(Package::Execution::BayouJs))
            throw std::runtime_error("unsupported package execution ABI");

        out.execution = static_cast<Package::Execution>(execution);
    }

    out.schema = in.get_string(4);

    const auto class_count = in.get(2);

    for (std::uint64_t i = 0; i < class_count; ++i) {
        Package::Class type{.name = in.get_string(2), .choices = {}};
        const auto choice_count = in.get(2);

        for (std::uint64_t j = 0; j < choice_count; ++j) {
            Package::Choice choice{.name = in.get_string(2), .allowed = {}};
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
        Package::Bundle bundle{.class_name = in.get_string(2), .hardware = in.get_string(2), .code = in.get_string(4)};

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
