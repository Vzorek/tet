#pragma once

#include "bricks/tet/objects.hpp"

// Envelope-only fixtures: cache tests do not execute game code.
inline std::vector<std::uint8_t> cache_package(std::string_view name, bool large) {
    using namespace bricks::tet;
    std::vector<std::uint8_t> bytes{'G', 3};
    const auto string = [&](std::string_view value, unsigned width) {
        detail::put(bytes, value.size(), width);
        bytes.insert(bytes.end(), value.begin(), value.end());
    };
    string(name, 2);
    detail::put(bytes, 1, 4);
    bytes.insert(bytes.end(), {0, 0, 1});
    string("", 4);
    detail::put(bytes, 1, 2);
    string(large ? "mast" : "beacon", 2);
    detail::put(bytes, large ? 2 : 0, 2);
    if (large) {
        string("site", 2);
        detail::put(bytes, 1, 2);
        string("creek", 2);
        string("team", 2);
        detail::put(bytes, 1, 2);
        string("red", 2);
    }

    detail::put(bytes, 1, 2);
    string(large ? "mast" : "beacon", 2);
    string("example-button", 2);
    string(large ? std::string(3000, ' ') : "", 4);
    return bytes;
}

namespace beacon_package {
inline const auto package = cache_package("beacon", false);
} // namespace beacon_package
namespace radio_line_package {
inline const auto package = cache_package("radio-line", true);
} // namespace radio_line_package
