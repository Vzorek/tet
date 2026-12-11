#pragma once

#include "bricks/tet/game/types.hpp"

#include <cstdint>

namespace bricks::tet::bayou::detail {

// Keep this integer permutation and the key order fixed for history replay.
constexpr std::uint32_t mix_random_word(std::uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

/// An identity's high bits are mixed in only when set, so a session-local number keys a draw as it did as a word.
constexpr std::uint32_t mix_identity(std::uint32_t key, DeviceId identity) {
    key = mix_random_word(key ^ static_cast<std::uint32_t>(identity));
    return identity >> 32 ? mix_random_word(key ^ static_cast<std::uint32_t>(identity >> 32)) : key;
}

constexpr std::uint32_t capture_word(const ExecutionContext& context, std::uint32_t operation, std::uint32_t capture,
                                     std::uint32_t element) {
    auto key = mix_random_word(0x9e3779b9u ^ context.epoch);
    key = mix_identity(key, context.origin_identity);
    // The permutation maps zero to zero, preserving legacy capture keys.
    key ^= mix_random_word(static_cast<std::uint32_t>(context.owner_identity));
    if (context.owner_identity >> 32)
        key = mix_random_word(key ^ static_cast<std::uint32_t>(context.owner_identity >> 32));

    key = mix_random_word(key ^ context.id.sequence);
    key = mix_random_word(key ^ operation);
    key = mix_random_word(key ^ capture);
    return mix_random_word(key ^ element);
}

// Multiply-high buckets differ by at most one source word out of 2^32.
// The 64-bit width also represents the entire inclusive uint32_t range.
constexpr std::uint32_t bounded_capture(std::uint32_t word, std::uint32_t min, std::uint32_t max) {
    const auto width = std::uint64_t{max} - min + 1;
    return min + static_cast<std::uint32_t>((word * width) >> 32);
}

} // namespace bricks::tet::bayou::detail
