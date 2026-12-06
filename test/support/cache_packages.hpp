#pragma once

#include "runtime_packages.hpp"

// Envelope-only fixtures: cache tests do not execute game code.
inline std::vector<std::uint8_t> cache_package(std::string_view name, bool large) {
    using namespace bricks::tet;
    const std::string type = large ? "mast" : "beacon";
    return test::encode_package({.name = std::string(name),
                                 .classes = {{.name = type}},
                                 .adapters = {{.class_index = 0,
                                               .device_type = "example-button",
                                               .code = large ? std::string(3000, ' ') : ""}}});
}

namespace beacon_package {
inline const auto package = cache_package("beacon", false);
} // namespace beacon_package
namespace radio_line_package {
inline const auto package = cache_package("radio-line", true);
} // namespace radio_line_package
