#pragma once

#include "bricks/tet/game/random.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace bricks::tet::bayou {

inline constexpr std::size_t max_setup_fields = 64;
inline constexpr std::size_t max_setup_entries = 64;

enum class InitKind : std::uint8_t { Literal, Random, Bundle };

struct Initializer {
    InitKind kind;
    // Literal value, random minimum, or bundle key, respectively.
    FieldValue first = 0;
    FieldValue last = 0; // Inclusive random maximum.
};

struct SetupField {
    std::uint32_t code;
    FieldBounds bounds;
    Initializer initializer;
};

struct SetupEntry {
    std::uint32_t key;
    FieldValue value;
};

struct SetupContext {
    std::array<std::uint8_t, 6> mac;
    std::uint32_t session_seed;
    std::span<const SetupEntry> row{};
};

namespace detail {

constexpr std::uint32_t setup_word(const SetupContext& context, std::uint32_t field) {
    // Keep the domain and input order stable across firmware versions.
    auto key = mix_random_word(0x73657475u ^ context.session_seed);
    for (const auto byte : context.mac)
        key = mix_random_word(key ^ byte);

    return mix_random_word(key ^ field);
}

constexpr bool within_setup_bounds(FieldValue value, FieldBounds bounds) {
    return value >= bounds.min && value <= bounds.max;
}

} // namespace detail

constexpr bool valid_setup(std::span<const SetupField> fields) {
    if (fields.size() > max_setup_fields)
        return false;

    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto& [code, bounds, init] = fields[i];
        if (bounds.min > bounds.max)
            return false;

        for (const auto& previous : fields.first(i)) {
            if (previous.code == code)
                return false;
        }

        switch (init.kind) {
        case InitKind::Literal:
            if (!detail::within_setup_bounds(init.first, bounds))
                return false;

            break;
        case InitKind::Random:
            if (init.first > init.last || init.first < bounds.min || init.last > bounds.max)
                return false;

            break;
        case InitKind::Bundle:
            break;
        default:
            return false;
        }
    }

    return true;
}

constexpr bool resolve_setup(std::span<const SetupField> fields, const SetupContext& context,
                             std::span<FieldValue> output) {
    if (output.size() != fields.size() || context.row.size() > max_setup_entries || !valid_setup(fields))
        return false;

    for (std::size_t i = 0; i < context.row.size(); ++i) {
        for (const auto& previous : context.row.first(i)) {
            if (previous.key == context.row[i].key)
                return false;
        }
    }

    std::array<FieldValue, max_setup_fields> resolved{};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto& [code, bounds, init] = fields[i];
        switch (init.kind) {
        case InitKind::Literal:
            resolved[i] = init.first;
            break;
        case InitKind::Random:
            resolved[i] = detail::bounded_capture(detail::setup_word(context, code), init.first, init.last);
            break;
        case InitKind::Bundle: {
            const auto entry = std::find_if(context.row.begin(), context.row.end(),
                                            [key = init.first](const SetupEntry& item) { return item.key == key; });
            if (entry == context.row.end() || !detail::within_setup_bounds(entry->value, bounds))
                return false;

            resolved[i] = entry->value;
            break;
        }
        }
    }

    for (std::size_t i = 0; i < fields.size(); ++i)
        output[i] = resolved[i];

    return true;
}

} // namespace bricks::tet::bayou
