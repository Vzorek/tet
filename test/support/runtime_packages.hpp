#pragma once

#include "bricks/tet/objects.hpp"

#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

// Runtime packages built by the `bayou_js_packages` CMake target, and variants of them for loading tests.
namespace bricks::tet::test {

inline std::vector<std::uint8_t> read_package(const std::string& directory, const std::string& game) {
    std::ifstream input(directory + "/" + game + "/package.bin", std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    if (bytes.empty())
        throw std::runtime_error("missing runtime package " + game);

    return bytes;
}

/// Version 3 package bytes, as documented in package.hpp. Tests only: the TypeScript build emits real packages.
inline std::vector<std::uint8_t> encode_package(const Package& package) {
    std::vector<std::uint8_t> out{detail::package_magic, detail::runtime_package_version};
    detail::put_string(out, package.name, 2);
    detail::put(out, package.revision, 4);
    detail::put(out, static_cast<std::uint8_t>(package.paused_events), 1);
    detail::put(out, static_cast<std::uint8_t>(package.required_root), 1);
    detail::put(out, static_cast<std::uint8_t>(package.execution), 1);
    detail::put_string(out, package.schema, 4);
    detail::put_count(out, package.classes.size());

    for (const auto& type : package.classes) {
        detail::put_string(out, type.name, 2);
        detail::put_count(out, type.choices.size());

        for (const auto& choice : type.choices) {
            detail::put_string(out, choice.name, 2);
            detail::put_count(out, choice.allowed.size());

            for (const auto& allowed : choice.allowed)
                detail::put_string(out, allowed, 2);
        }
    }

    detail::put_count(out, package.bundles.size());

    for (const auto& bundle : package.bundles) {
        detail::put_string(out, bundle.class_name, 2);
        detail::put_string(out, bundle.hardware, 2);
        detail::put_string(out, bundle.code, 4);
    }

    return out;
}

/**
 * @brief Another game from the same code: a new name or revision, bundles padded to `padding` more bytes, or every
 * bundle replaced by `code`.
 */
struct PackageVariant {
    std::string name;
    std::uint32_t revision = 1;
    std::size_t padding = 0;
    std::string code{};
};

inline std::vector<std::uint8_t> package_variant(std::span<const std::uint8_t> original,
                                                 const PackageVariant& variant) {
    auto package = decode_package(original);
    package.name = variant.name;
    package.revision = variant.revision;

    for (auto& bundle : package.bundles) {
        if (!variant.code.empty())
            bundle.code = variant.code;

        if (variant.padding)
            bundle.code += "\n//" + std::string(variant.padding, 'x') + "\n";
    }

    const auto out = encode_package(package);
    if (decode_package(out).name != variant.name)
        throw std::runtime_error("package variant does not round-trip");

    return out;
}

} // namespace bricks::tet::test
