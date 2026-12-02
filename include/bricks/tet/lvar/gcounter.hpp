#pragma once

#include "bricks/tet/lvar/result.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace bricks::tet::lvar {

/**
 * @brief Grow-only counter with one cumulative total per writer.
 *
 * Writers are added on their first contribution and never removed.
 */
struct GCounter {
    /**
     * @brief Stable device identity of a counter writer.
     */
    using Writer = std::uint64_t;

    /**
     * @brief Cumulative total contributed by one writer.
     */
    struct Contribution {
        Writer writer;
        std::uint64_t total;

        bool operator==(const Contribution&) const = default;
    };

    std::uint64_t _max_per_writer;
    std::vector<Contribution> _totals; ///< Sorted by writer, all totals nonzero.

    /**
     * @param limit Largest total a single writer may reach.
     */
    explicit GCounter(std::uint64_t limit) : _max_per_writer(limit) {}

    /**
     * @brief Check ordering and per-writer bounds.
     */
    bool valid() const {
        for (std::size_t i = 0; i < _totals.size(); ++i) {
            if (_totals[i].total == 0 || _totals[i].total > _max_per_writer ||
                (i != 0 && _totals[i - 1].writer >= _totals[i].writer))
                return false;
        }

        return true;
    }

    static bool before_writer(const Contribution& entry, Writer writer) {
        return entry.writer < writer;
    }

    /**
     * @brief Compute the new total for a local increment without applying it.
     * @param writer Local writer identity.
     * @param amount Increment.
     * @return The contribution to log and apply, or nullopt on overflow.
     */
    std::optional<Contribution> prepare_add(Writer writer, std::uint64_t amount) const {
        if (!valid())
            return std::nullopt;

        const auto it = std::lower_bound(_totals.begin(), _totals.end(), writer, before_writer);
        const auto current = it != _totals.end() && it->writer == writer ? it->total : 0;

        if (amount > _max_per_writer - current)
            return std::nullopt;

        return Contribution{.writer = writer, .total = current + amount};
    }

    /**
     * @brief Apply one writer's total, keeping the larger of old and new.
     */
    Change apply(Contribution contribution) {
        if (!valid() || contribution.total > _max_per_writer)
            return Change::Invalid;

        if (contribution.total == 0)
            return Change::Unchanged;

        auto it = std::lower_bound(_totals.begin(), _totals.end(), contribution.writer, before_writer);

        if (it == _totals.end() || it->writer != contribution.writer) {
            _totals.insert(it, contribution);
            return Change::Changed;
        }

        if (contribution.total <= it->total)
            return Change::Unchanged;

        it->total = contribution.total;
        return Change::Changed;
    }

    /**
     * @brief Add to one writer's total. Not a join: the caller must add each amount once.
     */
    Change add(Contribution amount) {
        const auto sum = prepare_add(amount.writer, amount.total);
        return sum ? apply(*sum) : Change::Invalid;
    }

    /**
     * @brief Join with another replica. Leaves state untouched on Invalid.
     */
    Change merge(const GCounter& other) {
        if (_max_per_writer != other._max_per_writer || !valid() || !other.valid())
            return Change::Invalid;

        if (this == &other)
            return Change::Unchanged;

        auto joined = *this;
        bool changed = false;

        for (const auto& entry : other._totals)
            changed |= joined.apply(entry) == Change::Changed;

        if (!changed)
            return Change::Unchanged;

        _totals.swap(joined._totals);
        return Change::Changed;
    }

    /**
     * @brief Threshold read: established once the sum of totals is at least `threshold`.
     */
    Observation at_least(std::uint64_t threshold) const {
        if (!valid())
            return Observation::Invalid;

        // Subtract instead of summing: the sum may overflow uint64_t.
        auto remaining = threshold;
        for (const auto& entry : _totals) {
            if (entry.total >= remaining)
                return Observation::Established;

            remaining -= entry.total;
        }

        return remaining == 0 ? Observation::Established : Observation::Pending;
    }
};

} // namespace bricks::tet::lvar
