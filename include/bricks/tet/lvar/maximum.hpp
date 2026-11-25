#pragma once

#include "bricks/tet/lvar/result.hpp"

#include <cstdint>

namespace bricks::tet::lvar {

/**
 * @brief Bounded integer LVar joined by max. Starts at the lower bound.
 */
struct Maximum {
    std::int64_t _min;
    std::int64_t _max;
    std::int64_t _value;

    /**
     * @param lower Bottom value.
     * @param upper Largest allowed value.
     */
    Maximum(std::int64_t lower, std::int64_t upper) : _min(lower), _max(upper), _value(lower) {}

    /**
     * @brief Check bounds and that the value lies within them.
     */
    bool valid() const {
        return _min <= _max && _value >= _min && _value <= _max;
    }

    /**
     * @brief Raise the value to at least `lower_bound`.
     * @param lower_bound New lower bound, within [min, max].
     */
    Change advance_to(std::int64_t lower_bound) {
        if (!valid() || lower_bound < _min || lower_bound > _max)
            return Change::Invalid;

        if (lower_bound <= _value)
            return Change::Unchanged;

        _value = lower_bound;
        return Change::Changed;
    }

    /**
     * @brief Join with another replica with the same bounds.
     */
    Change merge(const Maximum& other) {
        if (_min != other._min || _max != other._max || !other.valid())
            return Change::Invalid;

        return advance_to(other._value);
    }

    /**
     * @brief Threshold read: established once the value is at least `threshold`.
     */
    Observation at_least(std::int64_t threshold) const {
        if (!valid() || threshold < _min || threshold > _max)
            return Observation::Invalid;

        return _value >= threshold ? Observation::Established : Observation::Pending;
    }
};

} // namespace bricks::tet::lvar
