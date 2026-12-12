#pragma once

#include "bricks/tet/shared/values.hpp"

#include <array>
#include <utility>

namespace bricks::tet::shared {

/**
 * @brief The root's side of shared values: every write of the session in the order it happened, and the values that gives
 * (docs/full-root.md).
 *
 * A write heard late takes its place in the past. The values are saved before the first write of each minute, and only
 * what follows the save before a late write is computed again, until the values come out as they were. The tables that
 * grow with the session are single blocks, which an s3-root puts in its PSRAM; smaller ones would take its internal RAM.
 */
class Order {
  public:
    /// The entries a table holds by default: 390,000 take 6.2 MB, as an s3-root has.
    static constexpr std::size_t default_capacity = 390'000;

    /**
     * With the game's values in `slots`, and the values of devices and what is counted of them in `devices`. The table of
     * entries is reserved at once, `capacity` of them: growing it would need it twice.
     */
    explicit Order(std::span<const Slot> slots, Devices devices = {}, std::size_t capacity = default_capacity)
        : m_slots(slots.begin(), slots.end()), m_table(std::move(devices)), m_capacity(capacity) {
        m_devices.index(organizer);
        m_entries.reserve(capacity);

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

        if (!device || !placed(*device, write))
            return false;

        m_counted.resize(std::max<std::size_t>(m_counted.size(), *device + 1));
        m_counted[*device] = {write.number, ++m_number};

        // A full table takes no more: the write counts last, and nothing is tested again.
        if (m_entries.size() + write.parts.size() > m_capacity) {
            values();
            m_full = true;

            for (const auto& part : write.parts)
                apply(m_values, m_own, Entry::of(*device, write, part));

            return true;
        }

        for (const auto& part : write.parts) {
            m_entries.push_back(Entry::of(*device, write, part));
            m_entries.back().when = std::min(write.when, now);
        }

        return true;
    }

    /// Whether the table is full, so that nothing is tested any more.
    bool full() const {
        return m_full;
    }

    /// How many entries the table holds, of `capacity`.
    std::size_t entries() const {
        return m_entries.size();
    }

    std::size_t capacity() const {
        return m_capacity;
    }

    /// The bytes of the values saved at each minute, which the table does not hold.
    std::size_t saved_bytes() const {
        return (m_saved.size() * sizeof(Value)) + (m_saved_own.size() * sizeof(std::int32_t));
    }

    /// The values of devices and what is counted of them.
    const Devices& devices() const {
        return m_table;
    }

    /// What count `count` gives now.
    std::int32_t work_out(std::size_t count) {
        values();
        return m_table.work_out(count, m_places, m_own);
    }

    /// An event of a device, as its record says: what `check` adds to it.
    struct Event {
        DeviceId device = 0;
        std::uint32_t when = 0;
        std::uint16_t write = 0; ///< The number of what it wrote, or 0.
        std::uint16_t last = 0;  ///< The number of the device's last write before it.
        std::uint8_t code = 0;
        Application application = Application::ManualHighSeverity;
        bool merges = false; ///< It has a merge.
    };

    /**
     * Adds to `event` a test of shared values that its condition made, or a change that its merge would make. From
     * then on it is a conflict while a test does not hold where it happened, and if the merge applies, its changes
     * take the place of what the event wrote.
     */
    void check(const Event& event, const Part& part) {
        const auto index = m_devices.index(event.device);

        if (!index || m_entries.size() == m_capacity)
            return;

        // What wrote nothing comes before the device's next write.
        const auto number = event.write ? event.write : static_cast<std::uint16_t>(std::min(event.last + 1, 0xffff));
        Entry entry{event.when, part.amount, number, *index, event.code, part.slot,
                    part.operation, event.merges ? event.application : Application::ManualHighSeverity};
        entry.merges = event.merges;
        entry.merge = !tests(part.operation);
        entry.alone = !event.write;
        m_entries.push_back(entry);

        // It may be merged at once, without a write that says so.
        m_number += event.application == Application::Auto && event.when <= m_settled;
    }

    /// Calls `report(device, entry)`, in the order things happened, for each event that is a conflict or merged, with
    /// its first test that fails, or if none does any more its first.
    template <class Report> void conflicts(Report&& report) {
        values();

        for (const auto& entry : m_entries) {
            if (entry.open || entry.merged)
                report(m_devices.id(entry.device), entry);
        }
    }

    /// As `conflicts`, for the console: `report(device, entry, fixed)` also has the values there would be now with its
    /// merge applied, or none. How much each would
    /// change is worked out once, while it stays open.
    template <class Report> void list(Report&& report) {
        std::vector<Fix> fixes;

        conflicts([&](DeviceId device, const Entry& entry) {
            std::vector<std::int32_t> fixed;

            if (entry.open && entry.merges && entry.whole) {
                const auto known = std::ranges::find_if(m_fixes, [&](const Fix& fix) {
                    return fix.when == entry.when && fix.device == entry.device && fix.event == entry.event;
                });
                fixes.push_back(known != m_fixes.end() ? *known : Fix{entry.when, entry.device, entry.event, {}});
                auto& changes = fixes.back().changes;

                if (known == m_fixes.end()) {
                    for (const auto& value : preview(device, entry.when))
                        changes.push_back(std::int64_t{value.value} - m_values[changes.size()].value);
                }

                for (std::size_t i = 0; i < changes.size(); ++i)
                    fixed.push_back(Effect{changes[i], m_slots[i].low, m_slots[i].high}.apply(m_values[i].value));
            }

            report(device, entry, fixed);
        });

        m_fixes = std::move(fixes);
    }

    /// How many events are conflicts, undecided, of `application`.
    std::size_t conflicts(Application application) {
        values();
        return m_open[static_cast<std::size_t>(application)];
    }

    /// How many in all.
    std::size_t conflicts() {
        values();
        return m_open[0] + m_open[1] + m_open[2];
    }

    /// Whether `device`'s event at session clock `when` is a conflict with a merge, but what it wrote is not there.
    bool unheard(DeviceId device, std::uint32_t when) {
        values();

        const auto index = m_devices.find(device);
        return std::any_of(first_at(when), m_entries.end(), [&](const Entry& entry) {
            return index && entry.when == when && entry.device == *index && entry.merges && entry.open && !entry.whole;
        });
    }

    /// The organizer's decision about `device`'s event at session clock `when`; false if it is no conflict nor merged, or
    /// has no merge to apply.
    bool decide(DeviceId device, std::uint32_t when, Decision decision) {
        values();

        if (m_full)
            return false;

        const auto index = m_devices.find(device);
        const auto apply = decision == Decision::Apply;
        const auto its = [&](const Entry& entry) {
            return index && entry.device == *index && tests(entry.operation) && (!apply || entry.merges);
        };
        const auto first = first_at(when);
        const auto end = std::find_if(first, m_entries.end(), [&](const Entry& entry) { return entry.when != when; });

        if (std::none_of(first, end, [&](const Entry& entry) {
                return its(entry) && (apply ? entry.failed && entry.whole && !entry.merged : entry.open || entry.merged);
            }))
            return false;

        for (auto at = first; at != end; ++at) {
            if (its(*at)) {
                at->applied = apply;
                at->dismissed = !apply;
            }
        }

        ++m_number;
        compute(when / minute_ms, when / minute_ms);
        return true;
    }

    /// The values there would be if the organizer applied the merge of `device`'s event at session clock `when`; none if
    /// that is not possible.
    std::vector<Value> preview(DeviceId device, std::uint32_t when) {
        values();

        const auto first = static_cast<std::ptrdiff_t>(first_at(when) - m_entries.begin());
        const std::vector was(m_entries.begin() + first, std::ranges::upper_bound(m_entries, when, {}, &Entry::when));
        const auto number = m_number;
        m_previewing = true;

        if (!decide(device, when, Decision::Apply)) {
            m_previewing = false;
            return {};
        }

        auto out = m_values;

        // And back.
        for (std::size_t i = 0; i < was.size(); ++i) {
            auto& entry = m_entries[static_cast<std::size_t>(first) + i];
            entry.applied = was[i].applied;
            entry.dismissed = was[i].dismissed;
        }

        m_number = number;
        compute(when / minute_ms, when / minute_ms);
        m_previewing = false;
        return out;
    }

    /// An event whose merge took its place.
    struct Merged {
        DeviceId device = 0;
        std::uint32_t when = 0;
        std::uint8_t event = 0;
    };

    /// The events whose merge took their place since the last call, each once: under `corrections: "liveCorrections"`
    /// the root has their devices run it too (docs/full-root.md).
    std::vector<Merged> taken() {
        values();
        return std::exchange(m_taken, {});
    }

    /// Whether events up to session clock `until` wait for their merge to apply by itself.
    bool unsettled(std::uint32_t until) {
        if (!conflicts(Application::Auto))
            return false;

        const auto at = waiting();
        return at != m_entries.end() && at->when <= until;
    }

    /// Applies the merges that apply by themselves, of events up to session clock `until`, from now on.
    void settle(std::uint32_t until) {
        values();

        if (m_full)
            return;

        const auto first = waiting();
        m_settled = std::max(m_settled, until);
        ++m_number;

        if (first != m_entries.end())
            compute(first->when / minute_ms, until / minute_ms);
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

    /// What gives a new session the values of this one.
    std::vector<Part> changes() {
        std::vector<Part> out;

        for (const auto& value : values()) {
            const auto slot = static_cast<std::uint8_t>(&value - m_values.data());

            if (value.value != m_slots[slot].initial)
                out.push_back({Operation::Set, slot, value.value});
        }

        return out;
    }

    /// How many writes are counted, and how often merges came or went.
    std::uint32_t number() const {
        return m_number;
    }

    /// The answer for the devices that have the answer of number `since` or a later one.
    Confirmation confirm(std::uint32_t since = 0) {
        const auto now = values();
        Confirmation out{.number = m_number, .since = since, .values = {now.begin(), now.end()}, .counters = {}};

        for (std::size_t i = 0; i < m_counted.size(); ++i) {
            if (m_counted[i].at <= since)
                continue;

            out.counters.push_back({m_devices.id(static_cast<std::uint8_t>(i)), m_counted[i].write});

            if (i < m_places.size())
                m_table.pack(m_places[i], m_own, out.counters.back());
        }

        return out;
    }

  private:
    static constexpr std::uint32_t minute_ms = 60'000;

    /// How much the merge of a conflict would change each value, as last worked out.
    struct Fix {
        std::uint32_t when = 0;
        std::uint8_t device = 0;
        std::uint8_t event = 0;
        std::vector<std::int64_t> changes;
    };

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

        compute(first, last);
    }

    /// Computes the values again from `first`, a minute where something changed, as it did up to minute `last`.
    void compute(std::uint32_t first, std::uint32_t last) {
        auto index = saved(first);
        auto values = std::vector(values_at(index), values_at(index + 1));
        auto own = std::vector(own_at(index), own_at(index + 1));

        for (auto at = first_at(first * minute_ms); at != m_entries.end();) {
            if (at->when / minute_ms != m_minutes[index]) {
                ++index;

                if (m_minutes[index] > last && std::equal(values.begin(), values.end(), values_at(index)) &&
                    std::equal(own.begin(), own.end(), own_at(index)))
                    return;

                std::ranges::copy(values, values_at(index));
                std::ranges::copy(own, own_at(index));
            }

            const auto end = std::find_if(at, m_entries.end(), [&](const Entry& entry) {
                return entry.when != at->when || entry.device != at->device || entry.number != at->number ||
                       entry.alone != at->alone || (entry.alone && entry.event != at->event);
            });
            happen(values, own, at, end);
            at = end;
        }

        m_values = std::move(values);
        m_own = std::move(own);
    }

    /// Makes sure `minute` has saved values. Nothing happened between it and the next saved one, so far.
    void save(std::uint32_t minute) {
        const auto index = saved(minute);

        if (index < m_minutes.size() && m_minutes[index] == minute)
            return;

        const auto values = index < m_minutes.size() ? std::vector(values_at(index), values_at(index + 1)) : m_values;
        const auto own = index < m_minutes.size() ? std::vector(own_at(index), own_at(index + 1)) : m_own;
        m_saved.insert(values_at(index), values.begin(), values.end());
        m_saved_own.insert(own_at(index), own.begin(), own.end());
        m_minutes.insert(m_minutes.begin() + static_cast<std::ptrdiff_t>(index), minute);
    }

    /// Gives device `device` its place among the values of devices, if `write` is its first to set one; false if `write`
    /// sets one that is not of the device's class. The values saved at each minute make room for it.
    bool placed(std::uint8_t device, const Write& write) {
        for (const auto& part : write.parts) {
            if (part.operation != Operation::Own)
                continue;

            if (part.slot >= m_table.fields.size())
                return false;

            const auto cls = m_table.fields[part.slot].cls;
            m_places.resize(std::max<std::size_t>(m_places.size(), device + 1));

            if (m_places[device].cls == cls)
                continue;

            if (m_places[device].cls != Place::none)
                return false;

            const auto width = m_own.size();
            m_places[device] = m_table.place(cls, m_own);
            const auto added = m_own.size() - width;
            std::vector<std::int32_t> saved;
            saved.reserve(m_minutes.size() * m_own.size());

            for (std::size_t i = 0; i < m_minutes.size(); ++i) {
                const auto block = m_saved_own.begin() + static_cast<std::ptrdiff_t>(i * width);
                saved.insert(saved.end(), block, block + static_cast<std::ptrdiff_t>(width));
                saved.insert(saved.end(), added, absent);
            }

            m_saved_own = std::move(saved);
        }

        return true;
    }

    /// The index of the first saved minute that is not before `minute`.
    std::size_t saved(std::uint32_t minute) const {
        return static_cast<std::size_t>(std::ranges::lower_bound(m_minutes, minute) - m_minutes.begin());
    }

    std::vector<Value>::iterator values_at(std::size_t index) {
        return m_saved.begin() + static_cast<std::ptrdiff_t>(index * m_slots.size());
    }

    std::vector<std::int32_t>::iterator own_at(std::size_t index) {
        return m_saved_own.begin() + static_cast<std::ptrdiff_t>(index * m_own.size());
    }

    using Entries = std::vector<Entry>::iterator;

    /// The first entry from session clock `when` on.
    Entries first_at(std::uint32_t when) {
        return std::ranges::lower_bound(m_entries, when, {}, &Entry::when);
    }

    /// The first event that waits for its merge to apply by itself.
    Entries waiting() {
        return std::find_if(std::ranges::upper_bound(m_entries, m_settled, {}, &Entry::when), m_entries.end(),
                            [](const Entry& entry) { return entry.open && entry.application == Application::Auto; });
    }

    /// One event happens, all its entries: its changes, or its merge's if that applies.
    void happen(std::vector<Value>& values, std::vector<std::int32_t>& own, Entries first, Entries end) {
        const auto changes = std::find_if(first, end, [](const Entry& entry) { return !tests(entry.operation); });

        // What it wrote must be here to be judged by, or taken back: it may be heard later, or count at another time (a
        // wrong clock's).
        const auto whole = first->alone || std::any_of(changes, end, [](const Entry& entry) { return !entry.merge; });

        // The values as its own changes leave them, which its postcondition tests.
        std::vector<Value> left;
        std::vector<std::int32_t> left_own;

        if (whole && std::any_of(first, changes, [](const Entry& test) { return after(test.operation); })) {
            left = values;
            left_own = own;

            for (auto at = changes; at != end; ++at) {
                if (!at->merge)
                    apply(left, left_own, *at);
            }
        }

        const auto failed = std::find_if(first, changes, [&](const Entry& test) {
            return after(test.operation) ? fails(left, left_own, test) : fails(values, own, test);
        });
        bool merged = false;

        if (first != changes) {
            const auto itself = failed != changes && !first->dismissed && first->application == Application::Auto && first->when <= m_settled;
            merged = first->merges && whole && (first->applied || itself);
        }

        for (auto at = first; at != changes; ++at) {
            auto& open = m_open[static_cast<std::size_t>(at->application)];
            open -= at->open;
            at->whole = whole;
            at->failed = at == failed;
            at->open = at == failed && !at->dismissed && !merged;
            at->merged = merged && at == (failed != changes ? failed : first);
            open += at->open;

            if (at->merged && !at->taken && !m_previewing) {
                at->taken = true;
                m_taken.push_back({m_devices.id(at->device), at->when, at->event});
            }
        }

        for (auto at = changes; at != end; ++at) {
            if (at->merge == merged)
                apply(values, own, *at);
        }
    }

    /// Whether `test` fails, of a value of the game or of a count of devices.
    bool fails(const std::vector<Value>& values, const std::vector<std::int32_t>& own, const Entry& test) const {
        const auto count = static_cast<std::size_t>(test.slot) - values.size();

        if (test.slot >= values.size() && count >= m_table.counts.size())
            return false;

        const auto value = test.slot < values.size() ? values[test.slot].value : m_table.work_out(count, m_places, own);
        return at_least(test.operation) ? value < test.amount : value > test.amount;
    }

    void apply(std::vector<Value>& values, std::vector<std::int32_t>& own, const Entry& entry) {
        if (entry.operation == Operation::Own) {
            const auto& field = m_table.fields[entry.slot];

            if (entry.device < m_places.size() && m_places[entry.device].cls == field.cls)
                own[m_table.at(m_places[entry.device], entry.slot)] = std::clamp(entry.amount, field.low, field.high);

            return;
        }

        if (entry.slot >= values.size())
            return;

        auto& value = values[entry.slot];
        value.value = Effect::of(m_slots[entry.slot], entry.operation, entry.amount).apply(value.value);

        // The organizer's also overrides the rest of its millisecond.
        if (entry.operation == Operation::Set)
            value.set_at = entry.when + (m_devices.id(entry.device) == organizer);
    }

    std::vector<Slot> m_slots;
    Devices m_table;
    std::size_t m_capacity = 0;
    bool m_full = false;
    std::vector<Value> m_values; ///< By the entries replayed.
    std::vector<Place> m_places;    ///< Of devices' values, by device index.
    std::vector<std::int32_t> m_own; ///< The values of devices by the entries replayed, at their places.
    DeviceTable m_devices;
    std::vector<Counted> m_counted;       ///< By device index.
    std::uint32_t m_number = 0;           ///< See `number`.
    std::uint32_t m_settled = 0;          ///< Up to then, merges apply by themselves.
    std::array<std::size_t, 3> m_open{};  ///< Conflicts, by `Application`.
    std::vector<Fix> m_fixes;             ///< Of the conflicts last listed.
    std::vector<Entry> m_entries;         ///< In the order things happened, then those not replayed yet as they came.
    std::size_t m_replayed = 0;
    std::vector<std::uint32_t> m_minutes; ///< The minutes with a write.
    std::vector<Value> m_saved;           ///< The values before the first write of each of them,
    std::vector<std::int32_t> m_saved_own; ///< and those of devices.
    std::vector<Merged> m_taken; ///< See `taken`.
    bool m_previewing = false;   ///< `preview` takes nothing.
};

} // namespace bricks::tet::shared
