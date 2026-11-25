#pragma once

#include "bricks/tet/lvar/result.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace bricks::tet::lvar {

/**
 * @brief Which nodes of a fixed universe are connected, by any route.
 *
 * A partition into groups, joined by merging overlapping groups. Links themselves are not stored.
 */
struct Network {
    static constexpr std::size_t max_nodes = 256;

    std::vector<std::uint16_t> _leaders; ///< Smallest member of each node's group.

    /**
     * @param count Universe size, from 1 to max_nodes.
     */
    explicit Network(std::size_t count) : _leaders(count) {
        for (std::size_t i = 0; i < count; ++i)
            _leaders[i] = static_cast<std::uint16_t>(i);
    }

    /**
     * @brief Check the size and that every leader leads itself.
     */
    bool valid() const {
        if (_leaders.empty() || _leaders.size() > max_nodes)
            return false;

        for (std::size_t i = 0; i < _leaders.size(); ++i) {
            if (_leaders[i] > i || _leaders[_leaders[i]] != _leaders[i])
                return false;
        }

        return true;
    }

    /**
     * @brief Link two different nodes, merging their groups.
     */
    Change connect(std::size_t a, std::size_t b) {
        if (!valid() || a >= _leaders.size() || b >= _leaders.size() || a == b)
            return Change::Invalid;

        auto low = _leaders[a];
        auto high = _leaders[b];

        if (low == high)
            return Change::Unchanged;

        if (low > high)
            std::swap(low, high);

        for (auto& leader : _leaders) {
            if (leader == high)
                leader = low;
        }

        return Change::Changed;
    }

    /**
     * @brief Join with another replica of the same universe. Leaves state untouched on Invalid.
     */
    Change merge(const Network& other) {
        if (_leaders.size() != other._leaders.size() || !valid() || !other.valid())
            return Change::Invalid;

        bool changed = false;

        for (std::size_t i = 0; i < other._leaders.size(); ++i) {
            if (other._leaders[i] != i)
                changed |= connect(i, other._leaders[i]) == Change::Changed;
        }

        return changed ? Change::Changed : Change::Unchanged;
    }

    /**
     * @brief Threshold read: established once all listed nodes are in one group.
     * @param nodes Node indices; Invalid if any is out of range.
     */
    Observation connected(std::span<const std::size_t> nodes) const {
        if (!valid())
            return Observation::Invalid;

        for (const auto node : nodes) {
            if (node >= _leaders.size())
                return Observation::Invalid;
        }

        for (const auto node : nodes) {
            if (_leaders[node] != _leaders[nodes.front()])
                return Observation::Pending;
        }

        return Observation::Established;
    }
};

} // namespace bricks::tet::lvar
