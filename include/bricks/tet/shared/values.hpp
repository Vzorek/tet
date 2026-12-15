#pragma once

#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_id.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

/**
 * Shared values: the values many devices change in a game with a full root (docs/full-root.md). Devices gossip
 * their writes and hold them until the root has counted them (`Held`); the root puts them in the order they happened
 * (`Order`).
 */
namespace bricks::tet::shared {

/// How a shared value changes. A record as a `Latest` is several slots, which one write sets together.
enum class Kind : std::uint8_t { Sum, Max, Min, Flag, Latest, Bounded };

/// One shared value as the game declares it, with the range it keeps to; a Flag's is to be declared 0 to 1.
struct Slot {
    Kind kind = Kind::Sum;
    std::int32_t initial = 0;
    std::int32_t low = std::numeric_limits<std::int32_t>::min();
    std::int32_t high = std::numeric_limits<std::int32_t>::max();
};

/// A number in the `global` state of a class that `all` reads (docs/state.md): each device of the class writes its own
/// (`Operation::Own`). The fields of a class are next to each other, in the order of its state.
struct Field {
    std::uint8_t cls = 0;   ///< The class's index.
    std::uint8_t index = 0; ///< The field's, in the class's state.
    std::int32_t low = 0;
    std::int32_t high = 0;

    /// What it takes in the root's answer.
    std::uint8_t bytes() const {
        return high < 0x100 ? 1 : high < 0x10000 ? 2 : 4;
    }
};

/// A test that a device's value of `field` is from `low` to `high`.
struct Bound {
    std::uint8_t field = 0;
    std::int32_t low = 0;
    std::int32_t high = 0;
};

/// What `cls.all` works out over the devices of a class that have been heard of, of those whose values pass `where`:
/// how many, or the sum, the largest or the smallest of their `field`.
struct Count {
    enum class Of : std::uint8_t { Count, Sum, Max, Min };

    Of of = Of::Count;
    std::uint8_t cls = 0;
    std::uint8_t field = 0; ///< Not for `Count`.
    std::vector<Bound> where;
};

/// A writer's number of one of its writes: from 1 in each session, without gaps, at most `max_write`.
using WriteNumber = std::uint32_t;
/// What a write number takes in frames and records.
inline constexpr std::size_t write_number_bytes = 4;
/// A writer that made this many writes makes no more: it stops with `Error::Requests` (docs/errors.md#limits).
inline constexpr WriteNumber max_write = std::numeric_limits<WriteNumber>::max();

/// A device's value before it has written one: it is not counted.
inline constexpr std::int32_t absent = std::numeric_limits<std::int32_t>::min();

/// Where a table of devices' values has a device's: its class, and the first of its values.
struct Place {
    static constexpr std::uint8_t none = 0xff;

    std::uint8_t cls = none;
    std::uint32_t first = 0;
};

/// The last write of a device that the root has counted. In the root's answer, also the device's own values by then,
/// packed (`Devices::pack`): `owns` bytes of `own`, none if it has written none.
struct Counter {
    DeviceId device = 0;
    WriteNumber counted = 0;
    std::uint8_t owns = 0;
    std::uint8_t cls = Place::none; ///< The device's class, with its values.
    std::uint32_t own = 0;
};

/// The values of devices in a game, and the counts of them that its rules test (docs/full-root.md).
struct Devices {
    /// The bytes of a device's values in the root's answer.
    static constexpr std::size_t max_bytes = 4;

    std::vector<Field> fields;
    std::vector<Count> counts;

    bool empty() const {
        return fields.empty() && counts.empty();
    }

    /// The code of the first field of class `cls`, and how many it has.
    std::pair<std::size_t, std::size_t> of(std::uint8_t cls) const {
        const auto first = std::ranges::find(fields, cls, &Field::cls);
        const auto end = std::find_if(first, fields.end(), [&](const Field& field) { return field.cls != cls; });
        return {static_cast<std::size_t>(first - fields.begin()), static_cast<std::size_t>(end - first)};
    }

    /// The place of a device of class `cls` at the end of `values`, which grows by its fields, none written yet.
    Place place(std::uint8_t cls, std::vector<std::int32_t>& values) const {
        const Place out{.cls = cls, .first = static_cast<std::uint32_t>(values.size())};
        values.resize(values.size() + of(cls).second, absent);
        return out;
    }

    /// Where `place`'s value of field `field` is in its table.
    std::size_t at(const Place& place, std::uint8_t field) const {
        return place.first + field - of(place.cls).first;
    }

    /// Puts into `counter` the values a device at `place` has in `values`, if it has written them.
    void pack(const Place& place, std::span<const std::int32_t> values, Counter& counter) const {
        const auto [first, count] = of(place.cls);

        if (place.cls == Place::none || !count || values[place.first] == absent)
            return;

        counter.cls = place.cls;

        for (std::size_t i = 0; i < count; ++i) {
            const auto bytes = fields[first + i].bytes();
            counter.own = (bytes == 4 ? 0 : counter.own << (8 * bytes)) |
                          static_cast<std::uint32_t>(std::clamp(values[place.first + i], fields[first + i].low,
                                                                fields[first + i].high));
            counter.owns = static_cast<std::uint8_t>(counter.owns + bytes);
        }
    }

    /// Takes from `counter` into `values` the values of the device at `place`; false if they are not of its class.
    bool unpack(const Counter& counter, const Place& place, std::span<std::int32_t> values) const {
        const auto [first, count] = of(place.cls);
        std::size_t bytes = 0;

        for (std::size_t i = 0; i < count; ++i)
            bytes += fields[first + i].bytes();

        if (counter.cls != place.cls || counter.owns != bytes || !count)
            return false;

        auto own = counter.own;

        for (std::size_t i = count; i-- > 0;) {
            const auto width = fields[first + i].bytes();
            values[place.first + i] = static_cast<std::int32_t>(width == 4 ? own : own & ((1u << (8 * width)) - 1));
            own = width == 4 ? 0 : own >> (8 * width);
        }

        return true;
    }

    /// What count `count` gives over the devices at `places` in `values`; none of them: 0, or the field's bound.
    std::int32_t work_out(std::size_t count, std::span<const Place> places, std::span<const std::int32_t> values) const {
        const auto& it = counts[count];
        const auto first = of(it.cls).first;
        const auto value = [&](const Place& place, std::uint8_t field) { return values[place.first + field - first]; };
        auto out = std::int64_t{it.of == Count::Of::Min   ? fields[it.field].high
                                : it.of == Count::Of::Max ? fields[it.field].low
                                                          : 0};

        for (const auto& place : places) {
            if (place.cls != it.cls || place.first >= values.size() || values[place.first] == absent ||
                !std::ranges::all_of(it.where, [&](const Bound& bound) {
                    const auto held = value(place, bound.field);
                    return held >= bound.low && held <= bound.high;
                }))
                continue;

            switch (it.of) {
            case Count::Of::Count:
                ++out;
                break;
            case Count::Of::Sum:
                out += value(place, it.field);
                break;
            case Count::Of::Max:
                out = std::max<std::int64_t>(out, value(place, it.field));
                break;
            case Count::Of::Min:
                out = std::min<std::int64_t>(out, value(place, it.field));
                break;
            }
        }

        return static_cast<std::int32_t>(std::clamp<std::int64_t>(out, 0, std::numeric_limits<std::int32_t>::max()));
    }
};

/// One shared value.
struct Value {
    std::int32_t value = 0;
    std::uint32_t set_at = 0; ///< When it was last set: what happened before no longer matters.

    bool operator==(const Value&) const = default;
};

/// `Own` sets a value of the writing device itself (`Field`). The last four change nothing and are in no write: they are
/// tests of an event's precondition, or, after its own changes, of its postcondition.
enum class Operation : std::uint8_t { Add, Raise, Lower, Set, Own, AtLeast, AtMost, AtLeastAfter, AtMostAfter };

/// Whether it is a test, not a change.
constexpr bool tests(Operation operation) {
    return operation > Operation::Own;
}

/// Whether it is a test that comes after its event's own changes.
constexpr bool after(Operation operation) {
    return operation >= Operation::AtLeastAfter;
}

/// Whether it is a test of at least, not at most.
constexpr bool at_least(Operation operation) {
    return operation == Operation::AtLeast || operation == Operation::AtLeastAfter;
}

/// What an event of a device writes to a value of `kind`; the organizer may also set or add to any.
constexpr Operation operation(Kind kind) {
    switch (kind) {
    case Kind::Max:
    case Kind::Flag:
        return Operation::Raise;
    case Kind::Min:
        return Operation::Lower;
    case Kind::Latest:
        return Operation::Set;
    case Kind::Sum:
    case Kind::Bounded:
        break;
    }

    return Operation::Add;
}

/// Who applies an event's merge once its precondition turns out not to have held: the root once that is settled, or the
/// organizer, who is warned or only finds it listed.
enum class Application : std::uint8_t { Auto, ManualHighSeverity, ManualLowSeverity };

/// What becomes of a conflict: the event stands, its merge takes its place, or, of no one event, the merges that apply
/// by themselves do up to a time (`Order::settle`). Values are journaled.
enum class Decision : std::uint8_t { Dismiss, Apply, Settle };

/// One change of a write, or one test of a condition.
struct Part {
    Operation operation = Operation::Add;
    std::uint8_t slot = 0; ///< The shared value's.
    std::int32_t amount = 0;

    bool operator==(const Part&) const = default;
};

/// "Add `add`, then keep between `low` and `high`": any run of changes to one value is exactly one of these.
struct Effect {
    std::int64_t add = 0; ///< Wide, so that a run of any amounts adds up.
    std::int32_t low = std::numeric_limits<std::int32_t>::min();
    std::int32_t high = std::numeric_limits<std::int32_t>::max();

    static Effect of(const Slot& slot, Operation operation, std::int32_t amount) {
        const auto bound = std::clamp(amount, slot.low, slot.high);

        switch (operation) {
        case Operation::Add:
            return {amount, slot.low, slot.high};
        case Operation::Raise:
            return {0, bound, slot.high};
        case Operation::Lower:
            return {0, slot.low, bound};
        case Operation::Set:
        case Operation::Own:
            return {0, bound, bound};
        case Operation::AtLeast:
        case Operation::AtMost:
        case Operation::AtLeastAfter:
        case Operation::AtMostAfter:
            break;
        }

        return {};
    }

    std::int32_t apply(std::int32_t value) const {
        return static_cast<std::int32_t>(std::clamp<std::int64_t>(value + add, low, high));
    }

    /// This effect, then `next`.
    Effect then(const Effect& next) const {
        return {add + next.add, next.apply(low), next.apply(high)};
    }
};

/// The device the organizer's changes are counted under: the highest id, so they come last at their moment.
inline constexpr DeviceId organizer = environment_id;

/**
 * @brief What one event of a device did to shared values, complete in itself, so that anyone can hand it to the root.
 *
 * As bytes: the device's 6, u32 number, u32 when, u8 event, then each part's u8 operation, u8 slot and 4 bytes of
 * amount to the end, so one change takes 11 bytes besides the device and number. The device's own journal leaves the
 * device out (`encode_own`), as it is always the journal's.
 */
struct Write {
    static constexpr std::size_t own_fixed_bytes = write_number_bytes + 4 + 1; ///< Without the device.
    static constexpr std::size_t fixed_bytes = device_id_bytes + own_fixed_bytes;
    static constexpr std::size_t part_bytes = 1 + 1 + 4;
    /// What one event may change of the values of the game: the build's limit for an action, and the runtime's for a callback.
    static constexpr std::size_t max_game_parts = 4;
    /// What one event may change of its device's own values that `all` reads: a class's are at most `Devices::max_bytes`
    /// bytes, at least one each.
    static constexpr std::size_t max_own_parts = Devices::max_bytes;
    /// What one write holds, so that its size is known and every write that encodes decodes.
    static constexpr std::size_t max_parts = max_game_parts + max_own_parts;

    DeviceId device = 0;
    WriteNumber number = 0; ///< From 1, without gaps.
    std::uint32_t when = 0; ///< The session clock when it happened.
    std::uint8_t event = 0;
    std::vector<Part> parts; ///< At least one.

    bool operator==(const Write&) const = default;

    bool encode(bayou::detail::PacketWriter& out) const {
        out.bytes(id_bytes(device));
        return encode_own(out);
    }

    /// Its bytes but the device's.
    bool encode_own(bayou::detail::PacketWriter& out) const {
        if (parts.size() > max_parts)
            return false;

        out.value(number, write_number_bytes);
        out.value(when, 4);
        out.byte(event);

        for (const auto& part : parts) {
            out.byte(static_cast<std::uint8_t>(part.operation));
            out.byte(part.slot);
            out.value(static_cast<std::uint32_t>(part.amount), 4);
        }

        return out.ok();
    }

    /// The write `bytes` hold, or nothing if they are malformed.
    static std::optional<Write> decode(std::span<const std::uint8_t> bytes) {
        if (bytes.size() < device_id_bytes)
            return std::nullopt;

        DeviceId device = 0;

        for (const auto byte : bytes.first(device_id_bytes))
            device = device << 8 | byte;

        return decode_own(device, bytes.subspan(device_id_bytes));
    }

    /// The write of `device` that `bytes`, from `encode_own`, hold, or nothing if they are malformed.
    static std::optional<Write> decode_own(DeviceId device, std::span<const std::uint8_t> bytes) {
        Write out{.device = device, .parts = {}};
        bayou::detail::PacketReader in(bytes);
        in.value(out.number, write_number_bytes);
        in.value(out.when, 4);
        in.byte(out.event);

        if (!in.ok() || out.device == 0 || out.number == 0)
            return std::nullopt;

        do {
            Part part;
            in.value(part.operation, 1);
            in.byte(part.slot);
            in.value(part.amount, 4);

            if (!in.ok() || tests(part.operation))
                return std::nullopt;

            out.parts.push_back(part);

            if (out.parts.size() > max_parts)
                return std::nullopt;
        } while (!in.done());

        return out;
    }
};

/**
 * @brief The root's answer: results, and the writes counted in them.
 *
 * Its number is how many writes are counted in all, and how often merges came or went, so a newer answer has a higher
 * one and a root that restarts from its journal goes on from where it was.
 */
struct Confirmation {
    std::uint32_t number = 0;
    std::uint32_t since = 0; ///< It lists every counter that changed after the answer of this number; 0 is all.
    std::vector<Value> values;
    std::vector<Counter> counters;

    /// Its counter of `device`, or 0.
    WriteNumber counted(DeviceId device) const {
        const auto at = std::ranges::find(counters, device, &Counter::device);
        return at == counters.end() ? WriteNumber{0} : at->counted;
    }
};

/// A device's place in a table of writes (`DeviceTable`).
using DeviceIndex = std::uint16_t;

/// One part of a write, as tables keep it: a write's parts are neighbours. The root's also holds the tests of the event
/// that made it and the changes of that event's merge (`Order::check`), under the same number.
struct Entry {
    std::uint32_t when = 0;
    std::int32_t amount = 0;
    WriteNumber number = 0;   ///< Of an event that wrote nothing (`alone`), that of its device's next write.
    DeviceIndex device = 0;   ///< Its index.
    std::uint8_t event = 0;
    std::uint8_t slot = 0;
    Operation operation : 4 = Operation::Add; ///< Set by assignment: braces would narrow it.
    // The rest is a test's, but for `merge`.
    Application application : 2 = Application::Auto;
    bool merges : 1 = false;    ///< Its event has a merge.
    bool failed : 1 = false;    ///< The first test of its event that does not hold there.
    bool dismissed : 1 = false; ///< The organizer lets its event stand,
    bool applied : 1 = false;   ///< or applied the merge.
    bool open : 1 = false;      ///< `failed`, and the event stands, undecided.
    bool merged : 1 = false;    ///< The first test of an event whose merge took its place.
    bool merge : 1 = false;     ///< A change of a merge.
    bool whole : 1 = false;     ///< What its event wrote is here, if anything.
    bool alone : 1 = false;     ///< Its event wrote nothing.
    bool taken : 1 = false;     ///< `merged` was, so its device was told (`Order::taken`).

    /// An event's tests come before what it wrote.
    std::uint8_t phase() const {
        return tests(operation) ? 0 : 1;
    }

    static Entry of(DeviceIndex device, const Write& write, const Part& part) {
        Entry out{.when = write.when, .amount = part.amount, .number = write.number, .device = device,
                  .event = write.event, .slot = part.slot};
        out.operation = part.operation;
        return out;
    }
};

static_assert(sizeof(Entry) == 20);

/// The devices that tables of writes name by a two-byte index.
class DeviceTable {
  public:
    static constexpr std::size_t max_devices = 0x10000;

    /// The index of `id`, which is added if it is new.
    /// @throws std::length_error Past `max_devices`, which no game reaches.
    DeviceIndex index(DeviceId id) {
        if (const auto at = find(id))
            return *at;

        if (m_ids.size() == max_devices)
            throw std::length_error("more than 65536 devices wrote shared values");

        m_ids.push_back(id);
        return static_cast<DeviceIndex>(m_ids.size() - 1);
    }

    std::optional<DeviceIndex> find(DeviceId id) const {
        const auto at = std::ranges::find(m_ids, id, [](PackedId held) { return DeviceId{held}; });
        return at != m_ids.end() ? std::optional(static_cast<DeviceIndex>(at - m_ids.begin())) : std::nullopt;
    }

    DeviceId id(DeviceIndex index) const {
        return m_ids[index];
    }

    /// The order things happened: by time, at the same moment by the devices' ids, one device's by number, what
    /// wrote nothing first and by event.
    auto order() const {
        return [this](const auto& a, const auto& b) {
            return before(moment(a), moment(b));
        };
    }

  private:
    struct Moment {
        std::uint32_t when = 0;
        WriteNumber number = 0;
        DeviceIndex device = 0;
        std::uint8_t wrote = 0;
        std::uint8_t event = 0;
        std::uint8_t phase = 0;
    };

    static Moment moment(const auto& item) {
        Moment out{.when = item.when, .number = item.number, .device = item.device};

        if constexpr (requires { item.phase(); }) {
            out.wrote = !item.alone;
            out.event = item.alone ? item.event : 0;
            out.phase = item.phase();
        }

        return out;
    }

    /// Once, not in every sort: it saves kilobytes of flash.
    [[gnu::noinline]] bool before(Moment a, Moment b) const {
        return std::tuple(a.when, id(a.device), a.number, a.wrote, a.event, a.phase) <
               std::tuple(b.when, id(b.device), b.number, b.wrote, b.event, b.phase);
    }

    std::vector<PackedId> m_ids;
};

} // namespace bricks::tet::shared
