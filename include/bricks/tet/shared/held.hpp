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
 * (docs/full-root.md). The writes are in small blocks, so that growing needs no
 * second copy of them.
 */
class Held {
  public:
    static constexpr std::size_t cap = 512;
    static constexpr std::size_t combined_cap = 512;

    /// On device `own`, for whose writes there is always room, with the values of devices and their counts in `devices`.
    explicit Held(std::span<const Slot> slots, DeviceId own = 0, Devices devices = {})
        : m_slots(slots.begin(), slots.end()), m_table(std::move(devices)), m_own(own) {
        for (const auto& slot : m_slots)
            m_values.push_back({.value = slot.initial});
    }

    /**
     * Holds a write; false if it is known already, one before it is missing, or there is no room even to combine it,
     * which there is for this device's own.
     */
    bool hold(const Write& write) {
        if (write.parts.empty() || write.number != heard(write.device) + 1)
            return false;

        const auto index = add(write.device);

        if (!index || !placed(*index, write))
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
        m_latest = write.device == m_own ? m_latest : std::max(m_latest, write.when);
        return true;
    }

    /// The latest time of another device's write held.
    std::uint32_t latest() const {
        return m_latest;
    }

    /// Takes the root's answer, if it is newer than the last and reaches back to it, and forgets what it counts.
    void confirm(const Confirmation& confirmation) {
        if (confirmation.number <= m_confirmation || confirmation.since > m_confirmation ||
            confirmation.values.size() != m_slots.size())
            return;

        m_confirmation = confirmation.number;
        m_values = confirmation.values;

        for (const auto& counter : confirmation.counters) {
            if (counter.counted)
                count(counter.device, counter.counted);

            const auto index = counter.owns ? m_devices.find(counter.device) : std::nullopt;

            if (index && place(*index, counter.cls))
                m_table.unpack(counter, m_places[*index], m_root_own);
        }

        forget();
    }

    /// Takes it that the root has counted every write of this device before `write`, as a journal without them shows.
    void start(const Write& write) {
        count(m_own, write.number - 1);
        forget();
    }

    /// The value to show: the root's, then what is held. Past the values of the game, a count of devices.
    std::int32_t shown(std::uint8_t slot) const {
        if (slot >= m_slots.size())
            return count(slot - m_slots.size());

        auto value = m_values[slot].value;
        const auto apply = [&](std::uint32_t when, const Effect& effect) {
            if (when >= m_values[slot].set_at)
                value = effect.apply(value);
        };

        auto combined = m_combined.begin();
        const auto apply_combined = [&] {
            if (combined->slot == slot && !combined->own)
                apply(combined->when, combined->effect);

            ++combined;
        };

        for (const auto& entry : m_entries) {
            while (combined != m_combined.end() && m_devices.order()(*combined, entry))
                apply_combined();

            if (entry.slot == slot && entry.operation != Operation::Own)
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
            if (!m_progress[i].counted)
                continue;

            out.counters.push_back({m_devices.id(static_cast<std::uint8_t>(i)), m_progress[i].counted});

            if (i < m_places.size())
                m_table.pack(m_places[i], m_root_own, out.counters.back());
        }

        return out;
    }

    /// What count `count` gives: over the root's values of devices, with what is held on top.
    std::int32_t count(std::size_t count) const {
        if (count >= m_table.counts.size())
            return 0;

        auto values = m_root_own;
        const auto set = [&](std::uint8_t device, std::uint8_t field, std::int32_t value) {
            if (device < m_places.size() && field < m_table.fields.size() && m_places[device].cls == m_table.fields[field].cls)
                values[m_table.at(m_places[device], field)] = value;
        };

        for (const auto& entry : m_entries) {
            if (entry.operation == Operation::Own)
                set(entry.device, entry.slot, entry.amount);
        }

        for (const auto& combined : m_combined) {
            if (combined.own)
                set(combined.device, combined.slot, combined.effect.low);
        }

        return m_table.work_out(count, m_places, values);
    }

    /// The values of devices and their counts.
    const Devices& devices() const {
        return m_table;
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

    /// One device's combined writes to one value, at the newest one's place: of the game, or its own (`Field`).
    struct Combined {
        Effect effect;
        std::uint32_t when = 0;
        std::uint16_t number = 0;
        std::uint8_t device = 0;
        std::uint8_t slot = 0;
        bool own = false;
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
        erase(m_entries, [this](const Entry& entry) { return entry.number <= m_progress[entry.device].counted; });
        erase(m_combined, [this](const Combined& combined) {
            const auto& device = m_progress[combined.device];
            return device.heard == device.whole;
        });
    }

    /// Gives device `index` a place among the values of devices, for its class `cls`; false if it has another.
    bool place(std::uint8_t index, std::uint8_t cls) {
        m_places.resize(std::max<std::size_t>(m_places.size(), index + 1));

        if (m_places[index].cls == Place::none && cls != Place::none && m_table.of(cls).second)
            m_places[index] = m_table.place(cls, m_root_own);

        return m_places[index].cls == cls;
    }

    /// Whether every value of its own that `write` sets is of a field of its device's class.
    bool placed(std::uint8_t index, const Write& write) {
        return std::ranges::all_of(write.parts, [&](const Part& part) {
            return part.operation != Operation::Own ||
                   (part.slot < m_table.fields.size() && place(index, m_table.fields[part.slot].cls));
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
            return part.slot < (part.operation == Operation::Own ? m_table.fields.size() : m_slots.size());
        };
        const auto same = [&](const Part& part) {
            return [=](const Combined& combined) {
                return combined.device == index && combined.slot == part.slot &&
                       combined.own == (part.operation == Operation::Own);
            };
        };
        const auto fresh = std::ranges::count_if(
            write.parts, [&](const Part& part) { return changes(part) && std::ranges::none_of(m_combined, same(part)); });

        if (write.device != m_own && m_combined.size() + static_cast<std::size_t>(fresh) > combined_cap)
            return false;

        for (const auto& part : write.parts) {
            if (!changes(part))
                continue;

            const auto own = part.operation == Operation::Own;
            const auto slot = own ? Slot{.kind = Kind::Latest, .low = m_table.fields[part.slot].low,
                                         .high = m_table.fields[part.slot].high}
                                  : m_slots[part.slot];
            auto effect = Effect::of(slot, part.operation, part.amount);

            erase(m_combined, [&, matches = same(part)](const Combined& combined) {
                if (!matches(combined))
                    return false;

                effect = combined.effect.then(effect);
                return true;
            });
            insert(m_combined, Combined{effect, write.when, write.number, index, part.slot, own});
        }

        return true;
    }

    /// Puts `entry` in its place in the order things happened. By hand, as `std::deque`'s own takes kilobytes of flash.
    template <class T> void insert(std::deque<T>& entries, const T& entry) {
        entries.push_back(entry);

        for (auto at = entries.size() - 1; at && m_devices.order()(entry, entries[at - 1]); --at)
            std::swap(entries[at], entries[at - 1]);
    }

    /// Erases each that is `gone`, also by hand.
    template <class T, class Gone> static void erase(std::deque<T>& entries, Gone&& gone) {
        std::size_t kept = 0;

        for (const auto& entry : entries) {
            if (!gone(entry))
                entries[kept++] = entry;
        }

        while (entries.size() > kept)
            entries.pop_back();
    }

    std::vector<Slot> m_slots;
    Devices m_table;
    DeviceId m_own = 0;
    std::uint32_t m_latest = 0;
    std::vector<Place> m_places;          ///< Of devices' values, by device index.
    std::vector<std::int32_t> m_root_own; ///< The root's values of devices, at their places.
    std::vector<Value> m_values; ///< The root's.
    std::uint32_t m_confirmation = 0;
    DeviceTable m_devices;
    std::vector<Progress> m_progress; ///< By device index.
    std::deque<Entry> m_entries;      ///< In the order things happened, as are the combined ones.
    std::deque<Combined> m_combined;
};

} // namespace bricks::tet::shared
