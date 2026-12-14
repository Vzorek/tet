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

/// NVS "tet" key "marker": bit 24 set, the marking in bits 8 to 23, the colour in bits 0 to 7; none without it.
inline std::optional<bricks::tet::Marker> load() {
    nvs_handle_t nvs;
    std::uint32_t value = 0;

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u32(nvs, "marker", &value) != ESP_OK)
            value = 0;

        nvs_close(nvs);
    }

    if (!(value & (1u << 24)))
        return std::nullopt;

    return bricks::tet::Marker{.colour = static_cast<std::uint8_t>(value),
                               .marking = static_cast<std::uint16_t>(value >> 8)};
}

inline void store(const std::optional<bricks::tet::Marker>& marker) {
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));

    if (marker)
        ESP_ERROR_CHECK(nvs_set_u32(nvs, "marker", 1u << 24 | std::uint32_t{marker->marking} << 8 | marker->colour));
    else if (const auto erased = nvs_erase_key(nvs, "marker"); erased != ESP_ERR_NVS_NOT_FOUND)
        ESP_ERROR_CHECK(erased);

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

/**
 * `marker [<colour> <marking>|off]`, the rest of `in`: keeps the device's colour (up to 255) and marking (up to 65535),
 * by which a setup may link it, or forgets them, and tells `node`; alone, only prints them. Prints
 * `TET MARKER <colour> <marking>`, or `TET MARKER off`.
 */
template <class Node> void command(Node& node, bricks::tet::Words& in) {
    std::string colour, marking, extra;

    if (in >> colour) {
        if (colour == "off") {
            if (in >> extra)
                throw std::runtime_error("marker off takes nothing more");

            store(std::nullopt);
        } else {
            if (!(in >> marking) || in >> extra)
                throw std::runtime_error("marker takes a colour and a marking, or off");

            store(bricks::tet::Marker{.colour = static_cast<std::uint8_t>(decimal(colour, 255, "a colour")),
                                      .marking = static_cast<std::uint16_t>(decimal(marking, 65535, "a marking"))});
        }

        node.set_marker(load());
    }

    if (const auto marker = load())
        printf("TET MARKER %u %u\n", static_cast<unsigned>(marker->colour), static_cast<unsigned>(marker->marking));
    else
        printf("TET MARKER off\n");
}

} // namespace marker_console
