#pragma once

#include <cstdint>
#include <string_view>

namespace bricks::tet {

/// A device's own colour and marking, as a card's persistent page has them (docs/devices.md#colour-and-marking): by
/// them a setup may link it.
struct Marker {
    std::uint8_t colour = 0;
    std::uint16_t marking = 0;

    bool operator==(const Marker&) const = default;
};

// Human-assigned discovery alias; never used as transport or journal identity.
inline bool valid_device_identifier(std::string_view value) {
    if (value.size() > 12)
        return false;
    for (const char c : value) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true; // Empty clears the alias; an unconfigured device cannot match a link.
}

/// A device type heard over the radio, which a root's console prints as one word.
inline bool valid_device_type(std::string_view value) {
    if (value.size() > 64)
        return false;

    for (const char c : value) {
        if (c <= ' ' || c > '~')
            return false;
    }

    return true;
}

} // namespace bricks::tet
