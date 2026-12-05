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

/**
 * Whether the full root may reconcile local and neighborhood state, per game (the package's pause byte, bits 1–2).
 * Never: an event's local part is final and the root judges only its global writes. DuringPause: the same while the
 * game runs; the root's own operations and corrections reach devices only while paused. Always: the root replays whole
 * events in commit order. See tet/docs/neighborhood-interactions.md#remote-reconciliation.
 */
enum class Reconciliation : std::uint8_t { Never = 0, DuringPause = 1, Always = 2 };

/// Hard features depend on the package, even when running on a full root.
constexpr bool root_hard_features(RootType requirement) {
    return requirement == RootType::Full;
}

} // namespace bricks::tet
