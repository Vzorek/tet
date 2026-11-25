#pragma once

#include "bricks/tet/lvar/result.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bricks::tet::lvar {

/**
 * @brief Grow-only set over a fixed universe of members, stored as a bitset.
 */
struct FiniteSet {
    using Bits = std::vector<std::uint8_t>;
    std::size_t _member_count;
    Bits _bits;

    /**
     * @param count Universe size; must be nonzero.
     */
    explicit FiniteSet(std::size_t count) : _member_count(count), _bits(count / 8 + (count % 8 != 0)) {}

    /**
     * @brief Check that a bitset has the right size and no bits past `count`.
     */
    static bool valid(std::size_t count, std::span<const std::uint8_t> value) {
        if (count == 0 || value.size() != count / 8 + (count % 8 != 0))
            return false;

        return count % 8 == 0 || (value.back() >> (count % 8)) == 0;
    }

    /**
     * @brief Add one member.
     * @param member Member index, below the universe size.
     */
    Change include(std::size_t member) {
        if (member >= _member_count || !valid(_member_count, _bits))
            return Change::Invalid;

        auto& byte = _bits[member / 8];
        const auto mask = static_cast<std::uint8_t>(1u << (member % 8));

        if ((byte & mask) != 0)
            return Change::Unchanged;

        byte |= mask;
        return Change::Changed;
    }

    /**
     * @brief Join with another replica of the same universe. Leaves state untouched on Invalid.
     */
    Change merge(const FiniteSet& other) {
        if (_member_count != other._member_count || !valid(_member_count, _bits) ||
            !valid(other._member_count, other._bits))
            return Change::Invalid;

        bool changed = false;

        for (std::size_t i = 0; i < _bits.size(); ++i) {
            const auto joined = static_cast<std::uint8_t>(_bits[i] | other._bits[i]);
            changed |= joined != _bits[i];
            _bits[i] = joined;
        }

        return changed ? Change::Changed : Change::Unchanged;
    }

    /**
     * @brief Threshold read: established once every listed member is present.
     * @param members Member indices; Invalid if any is out of range.
     */
    Observation contains_all(std::span<const std::size_t> members) const {
        if (!valid(_member_count, _bits))
            return Observation::Invalid;

        for (std::size_t member : members) {
            if (member >= _member_count)
                return Observation::Invalid;
        }

        for (std::size_t member : members) {
            if (!contains(member))
                return Observation::Pending;
        }

        return Observation::Established;
    }

    /**
     * @brief Whether a member is present. `member` must be in range.
     */
    bool contains(std::size_t member) const {
        return (_bits[member / 8] & (1u << (member % 8))) != 0;
    }
};

} // namespace bricks::tet::lvar
