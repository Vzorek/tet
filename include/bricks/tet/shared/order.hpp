#pragma once

#include "bricks/tet/shared/values.hpp"

namespace bricks::tet::shared {

/**
 * @brief The root's side of shared values: every write of the run in the order it happened, and the values that gives
 * (tet/docs/shared-state.md#the-order-things-happened).
 *
 * A write heard late takes its place in the past. The values are saved before the first write of each minute, and only
 * what follows the save before a late write is computed again, until the values come out as they were. The tables that
 * grow with the run are single blocks, which an s3-root puts in its PSRAM; smaller ones would take its internal RAM.
 */
class Order {
  public:
    explicit Order(std::span<const Slot> slots) : m_slots(slots.begin(), slots.end()) {
        m_devices.index(organizer);

        for (const auto& slot : m_slots)
            m_values.push_back({.value = slot.initial});
    }

    /**
     * Counts a write first heard at session clock `now`; false if it is counted already, or one before it is not.
     * A write from after `now`, by a wrong clock, happens at `now`, so the root's journal must hold that too.
     */
    bool count(const Write& write, std::uint32_t now) {
        if (write.parts.empty() || write.number != counted(write.device) + 1)
            return false;

        const auto device = m_devices.index(write.device);

        if (!device)
            return false;

        m_counted.resize(std::max<std::size_t>(m_counted.size(), *device + 1));
        m_counted[*device] = {write.number, ++m_number};

        for (const auto& part : write.parts) {
            m_entries.push_back(Entry::of(*device, write, part));
            m_entries.back().when = std::min(write.when, now);
        }

        return true;
    }

    /// The organizer's change, at session clock `now`; false if there were too many.
    bool change(std::uint32_t now, std::vector<Part> parts) {
        const auto number = static_cast<std::uint16_t>(counted(organizer) + 1);
        return count({.device = organizer, .number = number, .when = now, .parts = std::move(parts)}, now);
    }

    /// The last write of `device` that is counted.
    std::uint16_t counted(DeviceId device) const {
        const auto at = m_devices.find(device);
        return at && *at < m_counted.size() ? m_counted[*at].write : 0;
    }

    /// The values by everything counted.
    std::span<const Value> values() {
        if (m_replayed != m_entries.size())
            replay();

        return m_values;
    }

    /// How many writes are counted.
    std::uint32_t number() const {
        return m_number;
    }

    /// The answer for the devices that have the answer of number `since` or a later one.
    Confirmation confirm(std::uint32_t since = 0) {
        const auto now = values();
        Confirmation out{.number = m_number, .since = since, .values = {now.begin(), now.end()}, .counters = {}};

        for (std::size_t i = 0; i < m_counted.size(); ++i) {
            if (m_counted[i].at > since)
                out.counters.push_back({m_devices.id(static_cast<std::uint8_t>(i)), m_counted[i].write});
        }

        return out;
    }

  private:
    static constexpr std::uint32_t minute_ms = 60'000;

    /// The last write counted of a device, and how many were counted in all by then.
    struct Counted {
        std::uint16_t write = 0;
        std::uint32_t at = 0;
    };

    /// Puts the new writes in their places and computes the values again from the first one's minute.
    void replay() {
        const auto fresh = m_entries.begin() + static_cast<std::ptrdiff_t>(m_replayed);
        std::stable_sort(fresh, m_entries.end(), m_devices.order());

        const auto first = fresh->when / minute_ms;
        const auto last = m_entries.back().when / minute_ms;

        for (auto at = fresh; at != m_entries.end(); ++at)
            save(at->when / minute_ms);

        std::inplace_merge(m_entries.begin(), fresh, m_entries.end(), m_devices.order());
        m_replayed = m_entries.size();

        auto index = saved(first);
        auto values = std::vector(values_at(index), values_at(index + 1));

        for (auto at = std::ranges::lower_bound(m_entries, first * minute_ms, {}, &Entry::when); at != m_entries.end();
             ++at) {
            if (at->when / minute_ms != m_minutes[index]) {
                ++index;

                if (m_minutes[index] > last && std::equal(values.begin(), values.end(), values_at(index)))
                    return;

                std::ranges::copy(values, values_at(index));
            }

            apply(values, *at);
        }

        m_values = std::move(values);
    }

    /// Makes sure `minute` has saved values. Nothing happened between it and the next saved one, so far.
    void save(std::uint32_t minute) {
        const auto index = saved(minute);

        if (index < m_minutes.size() && m_minutes[index] == minute)
            return;

        const auto values = index < m_minutes.size() ? std::vector(values_at(index), values_at(index + 1)) : m_values;
        m_saved.insert(values_at(index), values.begin(), values.end());
        m_minutes.insert(m_minutes.begin() + static_cast<std::ptrdiff_t>(index), minute);
    }

    /// The index of the first saved minute that is not before `minute`.
    std::size_t saved(std::uint32_t minute) const {
        return static_cast<std::size_t>(std::ranges::lower_bound(m_minutes, minute) - m_minutes.begin());
    }

    std::vector<Value>::iterator values_at(std::size_t index) {
        return m_saved.begin() + static_cast<std::ptrdiff_t>(index * m_slots.size());
    }

    void apply(std::vector<Value>& values, const Entry& entry) const {
        if (entry.operation == Operation::Local || entry.slot >= values.size())
            return;

        auto& value = values[entry.slot];
        value.value = Effect::of(m_slots[entry.slot], entry.operation, entry.amount).apply(value.value);

        // The organizer's also overrides the rest of its millisecond.
        if (entry.operation == Operation::Set)
            value.set_at = entry.when + (m_devices.id(entry.device) == organizer);
    }

    std::vector<Slot> m_slots;
    std::vector<Value> m_values; ///< By the entries replayed.
    DeviceTable m_devices;
    std::vector<Counted> m_counted;       ///< By device index.
    std::uint32_t m_number = 0;           ///< Writes counted.
    std::vector<Entry> m_entries;         ///< In the order things happened, then those not replayed yet as they came.
    std::size_t m_replayed = 0;
    std::vector<std::uint32_t> m_minutes; ///< The minutes with a write.
    std::vector<Value> m_saved;           ///< The values before the first write of each of them.
};

} // namespace bricks::tet::shared
