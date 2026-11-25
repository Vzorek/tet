#pragma once

#include "bricks/tet/lvar/result.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bricks::tet::lvar {

/**
 * @brief Highest level reached by each writer, joined by max per writer.
 *
 * Writers are added when they first reach a level and never removed.
 */
struct Levels {
    /**
     * @brief Stable device identity of a writer.
     */
    using Writer = std::uint64_t;

    /**
     * @brief Highest level reached by one writer.
     */
    struct Entry {
        Writer writer;
        std::uint64_t level;

        bool operator==(const Entry&) const = default;
    };

    std::uint64_t _max;
    std::vector<Entry> _entries; ///< Sorted by writer, all levels nonzero.

    /**
     * @param max Highest level, at least 1.
     */
    explicit Levels(std::uint64_t max) : _max(max) {}

    /**
     * @brief Check ordering and level bounds.
     */
    bool valid() const {
        if (_max == 0)
            return false;

        for (std::size_t i = 0; i < _entries.size(); ++i) {
            if (_entries[i].level == 0 || _entries[i].level > _max ||
                (i != 0 && _entries[i - 1].writer >= _entries[i].writer))
                return false;
        }

        return true;
    }

    /**
     * @brief Raise one writer's level, keeping the larger of old and new.
     */
    Change reach(Entry entry) {
        if (!valid() || entry.level == 0 || entry.level > _max)
            return Change::Invalid;

        const auto it = std::lower_bound(_entries.begin(), _entries.end(), entry.writer,
                                         [](const Entry& e, Writer writer) { return e.writer < writer; });

        if (it == _entries.end() || it->writer != entry.writer) {
            _entries.insert(it, entry);
            return Change::Changed;
        }

        if (entry.level <= it->level)
            return Change::Unchanged;

        it->level = entry.level;
        return Change::Changed;
    }

    /**
     * @brief Join with another replica. Leaves state untouched on Invalid.
     */
    Change merge(const Levels& other) {
        if (_max != other._max || !valid() || !other.valid())
            return Change::Invalid;

        if (this == &other)
            return Change::Unchanged;

        bool changed = false;

        for (const auto& entry : other._entries)
            changed |= reach(entry) == Change::Changed;

        return changed ? Change::Changed : Change::Unchanged;
    }

    /**
     * @brief Threshold read: established once that many different writers reached a level.
     * @param writers Number of writers.
     * @param level Level from 1 to the maximum.
     */
    Observation reached_by(std::uint64_t writers, std::uint64_t level) const {
        if (!valid() || level == 0 || level > _max)
            return Observation::Invalid;

        const auto count =
            std::count_if(_entries.begin(), _entries.end(), [&](const Entry& e) { return e.level >= level; });

        return static_cast<std::uint64_t>(count) >= writers ? Observation::Established : Observation::Pending;
    }
};

} // namespace bricks::tet::lvar
