#pragma once

#include <cstdint>

namespace bricks::tet {

/// Package requirement and local root capability. Never negotiated over radio.
enum class RootType : std::uint8_t { Partial = 0, Full = 1 };

constexpr bool supports_root(RootType capability, RootType requirement) {
    return (capability == RootType::Partial || capability == RootType::Full) &&
           (requirement == RootType::Partial || requirement == RootType::Full) &&
           (requirement == RootType::Partial || capability == RootType::Full);
}

/// Hard features depend on the package, even when running on a full root.
constexpr bool root_hard_features(RootType requirement) {
    return requirement == RootType::Full;
}

} // namespace bricks::tet
