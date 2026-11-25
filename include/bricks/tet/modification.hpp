#pragma once

#include <cstdint>

namespace bricks::tet {

/**
 * @brief One replicated write to a global state field.
 */
struct Modification {
    /**
     * @brief Kind of LVar write.
     */
    enum class Kind : std::uint8_t {
        Include = 1,
        Raise = 2,
        Advance = 3,
        Counter = 4, ///< Raise a writer's counter total.
        Add = 5,     ///< Add to a writer's counter total; not idempotent.
        Connect = 6, ///< Link two network nodes.
        Reach = 7,   ///< Raise a writer's level.
    };

    std::uint16_t field; ///< Index into the state definition.
    Kind kind;
    std::uint64_t value; ///< Member index, 1, bit-cast int64, counter total or amount, node pair or level, by kind.
    std::uint64_t writer = 0; ///< Counter or level writer; zero for other kinds.

    bool is_counter() const {
        return kind == Kind::Counter || kind == Kind::Add;
    }

    /// Whether the write belongs to one writer, who must also be its origin.
    bool has_writer() const {
        return is_counter() || kind == Kind::Reach;
    }

    bool operator==(const Modification&) const = default;
};

} // namespace bricks::tet
