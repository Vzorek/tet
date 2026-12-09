#pragma once

#include <string_view>

namespace bricks::tet {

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

} // namespace bricks::tet
