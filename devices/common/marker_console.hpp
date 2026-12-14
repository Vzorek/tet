#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/words.hpp"

#include "esp_err.h"
#include "nvs.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>

/// A device's own colour and marking (docs/devices.md#colour-and-marking), kept in NVS beside its class, and the console
/// command that sets them, shared by the devices.
namespace marker_console {

/// NVS "tet" key "marker": the marking in bits 8 to 23, the colour in bits 0 to 7; colour 0 and marking 0, the defaults,
/// without it.
inline bricks::tet::Marker load() {
    nvs_handle_t nvs;
    std::uint32_t value = 0;

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u32(nvs, "marker", &value) != ESP_OK)
            value = 0;

        nvs_close(nvs);
    }

    return bricks::tet::Marker{.colour = static_cast<std::uint8_t>(value), .marking = static_cast<std::uint16_t>(value >> 8)};
}

inline void store(const bricks::tet::Marker& marker) {
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_u32(nvs, "marker", std::uint32_t{marker.marking} << 8 | marker.colour));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

inline unsigned decimal(const std::string& word, unsigned most, const char* what) {
    unsigned value = 0;
    const auto* end = word.data() + word.size();
    const auto [at, error] = std::from_chars(word.data(), end, value, 10);

    if (word.empty() || error != std::errc{} || at != end || value > most)
        throw std::runtime_error(std::string(what) + " is a decimal number up to " + std::to_string(most));

    return value;
}

/// A colour and a marking in decimal words, as the console and the rg_box's screen take them.
inline bricks::tet::Marker parse(const std::string& colour, const std::string& marking) {
    return bricks::tet::Marker{.colour = static_cast<std::uint8_t>(decimal(colour, 255, "a colour")),
                               .marking = static_cast<std::uint16_t>(decimal(marking, 65535, "a marking"))};
}

/**
 * `marker [<colour> <marking>]`, the rest of `in`: keeps the device's colour (up to 255) and marking (up to 65535), by
 * which a setup may link it, and tells `node`; alone, only prints them. Prints `TET MARKER <colour> <marking>`. A device
 * never given them has colour 0 and marking 0.
 */
template <class Node> void command(Node& node, bricks::tet::Words& in) {
    std::string colour, marking, extra;

    if (in >> colour) {
        if (!(in >> marking) || in >> extra)
            throw std::runtime_error("marker takes a colour and a marking");

        store(parse(colour, marking));
        node.set_marker(load());
    }

    const auto marker = load();
    printf("TET MARKER %u %u\n", static_cast<unsigned>(marker.colour), static_cast<unsigned>(marker.marking));
}

} // namespace marker_console
