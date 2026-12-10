#pragma once

#include "bricks/tet/shared/values.hpp"

#include <deque>
#include <vector>

namespace bricks::tet::shared {

/**
 * @brief A device's side of shared values: the root's last answer and the writes it has not counted yet, its own and
 * others', shown on top of it in the order they happened.
 *
 * Of each device it has every write after the counter, without a gap, up to `heard`: first those held whole, which it
 * can hand over, then, from the moment `cap` are held whole, those combined into one effect per value
 * (tet/docs/shared-state.md#when-memory-runs-out-the-cap). The writes are in small blocks, so that growing needs no
 * second copy of them.
 */
class Held {
  public:
    static constexpr std::size_t cap = 512;
    static constexpr std::size_t combined_cap = 512;

    /**
     * On device `own`, for whose writes there is always room. After a reboot `saved` is the last answer it had, which
     * says of its own writes alone how many are counted: it is shown, but another's writes wait for an answer no older.
     */
    explicit Held(std::span<const Slot> slots, DeviceId own = 0, const Confirmation& saved = {})
        : m_slots(slots.begin(), slots.end()), m_own(own) {
        for (const auto& slot : m_slots)
            m_values.push_back({.value = slot.initial});

        if (!own)
            return;

        for (const auto& [id, counted] : saved.counters)
            count(id, counted);

        if (saved.values.size() == m_slots.size()) {
            m_values = saved.values;
            m_saved = saved.number;
        }
    }

    /**
     * Holds a write; false if it is known already, one before it is missing, or there is no room even to combine it,
     * which there is for this device's own.
     */
    bool hold(const Write& write) {
        if (m_saved && write.device != m_own)
            return false;

        if (write.parts.empty() || write.number != heard(write.device) + 1)
            return false;

        const auto index = add(write.device);

        if (!index)
            return false;

        auto& device = m_progress[*index];

        // What is held whole stays without a gap, so that the root can count it.
        if (device.heard == device.whole && writes() < cap) {
            for (const auto& part : write.parts)
                insert(m_entries, Entry::of(*index, write, part));

            device.whole = write.number;
        } else if (!combine(*index, write)) {
            return false;
        }

        device.heard = write.number;
        return true;
    }

    /// Takes the root's answer, if it is newer than the last and reaches back to it, and forgets what it counts.
    void confirm(const Confirmation& confirmation) {
        if (confirmation.number <= m_confirmation || confirmation.since > m_confirmation ||
            confirmation.number < m_saved || confirmation.values.size() != m_slots.size())
            return;

        m_confirmation = confirmation.number;
        m_saved = 0;
        m_values = confirmation.values;

        for (const auto& [id, counted] : confirmation.counters) {
            if (counted)
                count(id, counted);
        }

        forget();
    }

    /// Takes it that the root has counted every write of this device before `write`, as a journal without them shows.
    void start(const Write& write) {
        count(m_own, write.number - 1);
        forget();
    }

    /// The value to show: the root's, then what is held.
    std::int32_t shown(std::uint8_t slot) const {
        auto value = m_values[slot].value;
        const auto apply = [&](std::uint32_t when, const Effect& effect) {
            if (when >= m_values[slot].set_at)
                value = effect.apply(value);
        };

        auto combined = m_combined.begin();
        const auto apply_combined = [&] {
            if (combined->slot == slot)
                apply(combined->when, combined->effect);

            ++combined;
        };

        for (const auto& entry : m_entries) {
            while (combined != m_combined.end() && m_devices.order()(*combined, entry))
                apply_combined();

            if (entry.operation != Operation::Local && entry.slot == slot)
                apply(entry.when, Effect::of(m_slots[slot], entry.operation, entry.amount));
        }

        while (combined != m_combined.end())
            apply_combined();

        return value;
    }

    /// The last write of `device` that the root has counted or this device holds.
    std::uint16_t heard(DeviceId device) const {
        const auto at = m_devices.find(device);
        return at ? m_progress[*at].heard : 0;
    }

    /// The last write of `device` that the root has counted, as far as this device knows.
    std::uint16_t counted(DeviceId device) const {
        const auto at = m_devices.find(device);
        return at ? m_progress[*at].counted : 0;
    }

    /// A write held whole, to hand over.
    std::optional<Write> write(DeviceId device, std::uint16_t number) const {
        const auto at = m_devices.find(device);
        Write out{.device = device, .number = number, .parts = {}};

        for (const auto& entry : m_entries) {
            if (entry.device != at || entry.number != number)
                continue;

            out.when = entry.when;
            out.event = entry.event;
            out.parts.push_back({entry.operation, entry.slot, entry.amount});
        }

        return out.parts.empty() ? std::nullopt : std::optional(std::move(out));
    }

    /// The number of the root's last answer, 0 before the first.
    std::uint32_t number() const {
        return m_confirmation;
    }

    /// The root's last answer, for a device that is behind.
    Confirmation confirmation() const {
        Confirmation out{.number = m_confirmation, .values = m_values, .counters = {}};

        for (std::size_t i = 0; i < m_progress.size(); ++i) {
            if (m_progress[i].counted)
                out.counters.push_back({m_devices.id(static_cast<std::uint8_t>(i)), m_progress[i].counted});
        }

        return out;
    }

    /// The last write of each device with any that the root has not counted.
    std::vector<Counter> uncounted() const {
        std::vector<Counter> out;

        for (std::size_t i = 0; i < m_progress.size(); ++i) {
            if (m_progress[i].heard > m_progress[i].counted)
                out.push_back({m_devices.id(static_cast<std::uint8_t>(i)), m_progress[i].heard});
        }

        return out;
    }

    /// How many writes are held whole, at most `cap`.
    std::size_t writes() const {
        std::size_t out = 0;

        for (const auto& device : m_progress)
            out += device.whole - device.counted;

        return out;
    }

    /// How many combined effects are held, at most `combined_cap`.
    std::size_t combined() const {
        return m_combined.size();
    }

  private:
    /// How far one device's writes are known, by number.
    struct Progress {
        std::uint16_t counted = 0;
        std::uint16_t whole = 0; ///< Held whole up to here,
        std::uint16_t heard = 0; ///< and combined from there up to here.
    };

    /// One device's combined writes to one value, at the newest one's place.
    struct Combined {
        Effect effect;
        std::uint32_t when = 0;
        std::uint16_t number = 0;
        std::uint8_t device = 0;
        std::uint8_t slot = 0;
    };

    /// Device `id`'s writes up to `counted` are in the root's values.
    void count(DeviceId id, std::uint16_t counted) {
        const auto index = add(id);

        if (!index)
            return;

        auto& device = m_progress[*index];

        // Into or past what is combined, which goes: if into, the rest of it is to be heard again.
        if (counted > device.whole)
            device.whole = device.heard = counted;

        device.counted = std::max(device.counted, counted);
    }

    /// Forgets what is counted.
    void forget() {
        std::erase_if(m_entries,
                      [this](const Entry& entry) { return entry.number <= m_progress[entry.device].counted; });
        std::erase_if(m_combined, [this](const Combined& combined) {
            const auto& device = m_progress[combined.device];
            return device.heard == device.whole;
        });
    }

    /// The index of device `id`, which is added if it is new.
    std::optional<std::uint8_t> add(DeviceId id) {
        const auto index = m_devices.index(id);

        if (index && *index == m_progress.size())
            m_progress.emplace_back();

        return index;
    }

    /// Adds a write to its device's combined effects; false if it needs new ones and there is no room.
    bool combine(std::uint8_t index, const Write& write) {
        const auto changes = [this](const Part& part) {
            return part.operation != Operation::Local && part.slot < m_slots.size();
        };
        const auto find = [&](const Part& part) {
            return std::ranges::find_if(m_combined, [&](const Combined& combined) {
                return combined.device == index && combined.slot == part.slot;
            });
        };
        const auto fresh = std::ranges::count_if(
            write.parts, [&](const Part& part) { return changes(part) && find(part) == m_combined.end(); });

        if (write.device != m_own && m_combined.size() + static_cast<std::size_t>(fresh) > combined_cap)
            return false;

        for (const auto& part : write.parts) {
            if (!changes(part))
                continue;

            auto effect = Effect::of(m_slots[part.slot], part.operation, part.amount);

            if (const auto at = find(part); at != m_combined.end()) {
                effect = at->effect.then(effect);
                m_combined.erase(at);
            }

            insert(m_combined, Combined{effect, write.when, write.number, index, part.slot});
        }

        return true;
    }

    /// Puts `entry` in its place in the order things happened.
    template <class T> void insert(std::deque<T>& entries, const T& entry) {
        entries.insert(std::ranges::upper_bound(entries, entry, m_devices.order()), entry);
    }

    std::vector<Slot> m_slots;
    DeviceId m_own = 0;
    std::vector<Value> m_values; ///< The root's.
    std::uint32_t m_confirmation = 0;
    std::uint32_t m_saved = 0; ///< The number of the answer saved before a reboot, until there is one no older.
    DeviceTable m_devices;
    std::vector<Progress> m_progress; ///< By device index.
    std::deque<Entry> m_entries;      ///< In the order things happened, as are the combined ones.
    std::deque<Combined> m_combined;
};

} // namespace bricks::tet::shared
