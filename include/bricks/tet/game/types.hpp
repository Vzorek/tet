#pragma once

#include "bricks/tet/device_id.hpp"
#include "bricks/tet/device_limits.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>

namespace bricks::tet::bayou {

using Origin = std::uint8_t;
using Target = std::uint8_t;
using TimePoint = std::uint32_t;
inline constexpr Target no_target = 0xff;

/// Where a value lies in a class's state bytes or a record's values: its offset and width, 1, 2, 4 or 6 bytes, little
/// endian (tet/docs/state-layout.md#packing).
struct Placement {
    std::uint16_t offset = 0;
    std::uint8_t width = 0;
};

/// Bytes of a value whose declared maximum is `max`: 1, 2 or 4, or a device id's 6 (tet/docs/state-layout.md#widths).
constexpr std::uint8_t value_width(std::uint64_t max) {
    return max <= 0xff ? 1 : max <= 0xffff ? 2 : max <= 0xffff'ffff ? 4 : device_id_bytes;
}

/// The value at `at` in `state`.
constexpr std::uint64_t load_value(std::span<const std::uint8_t> state, Placement at) {
    std::uint64_t value = 0;
    for (std::size_t i = at.width; i-- > 0;)
        value = value << 8 | state[std::size_t{at.offset} + i];

    return value;
}

/// Writes `value` at `at` in `state`; false, and nothing written, if it does not fit the width.
constexpr bool store_value(std::span<std::uint8_t> state, Placement at, std::uint64_t value) {
    if (at.width < 8 && value >> (8 * at.width) != 0)
        return false;

    for (std::size_t i = 0; i < at.width; ++i, value >>= 8)
        state[std::size_t{at.offset} + i] = static_cast<std::uint8_t>(value);

    return true;
}

using FieldValue = std::uint32_t;

struct FieldBounds {
    FieldValue min = 0;
    FieldValue max = std::numeric_limits<FieldValue>::max();
};

/// A param the organizer may change during a run (tet/docs/scoped-setup.md#runtime-params), as the root class gives it.
struct RuntimeParam {
    std::string name;
    std::uint8_t event = 0; ///< The root class's event that changes it, its only input the value.
    std::uint8_t type = 0;  ///< The timeline event it pushes, its only data the value.
    FieldValue start = 0;   ///< Its value until a first change.
    FieldBounds bounds{};
};

/**
 * An event's capture: `count` values drawn at random, or recorded in its payload, each at the width its declared
 * maximum needs, a device id's (2⁴⁸ − 1) six bytes (tet/docs/state-layout.md#widths).
 */
struct RandomCapture {
    std::uint32_t code;
    FieldValue min;
    std::uint64_t max;
    std::uint32_t count;
    bool recorded = false;
    std::uint16_t offset = 0; ///< A recorded capture's first byte among the event's recorded values.

    constexpr std::uint8_t width() const {
        return value_width(max);
    }

    /// Where value `element` lies among the event's recorded values.
    constexpr Placement at(std::uint32_t element) const {
        return {.offset = static_cast<std::uint16_t>(offset + element * width()), .width = width()};
    }
};

struct OperationId {
    Origin origin = 0;
    std::uint32_t sequence = 0;
    bool operator==(const OperationId&) const = default;
};

/// How a monotonic field of a partial-root runtime class joins; the first three are `Lattice`'s codes.
enum class LvarKind : std::uint8_t { Flag = 0, Max = 1, Counter = 2, Keyed = 3 };

/**
 * What a recorded read takes (`observe`): an LVar's value, the max or sum over the neighbours in a range, or their
 * number, the owner id a neighbor binding bound (`Neighbor`, 0 for none), a value the bound neighbor advertised (`NeighborValue`), or the game
 * time at which another read's value was heard (`Heard`), or a physical value the device's poll function reported
 * (`Physical`). See tet/docs/neighborhood-interactions.md#neighbor-bindings and #physical-state.
 * A game with a full root also records a global field of a singleton class as this device heard it published
 * (`Global`), with the owner's game time at publishing as its heard time; see
 * tet/docs/neighborhood-interactions.md#global-reads.
 */
enum class Observation : std::uint8_t {
    Environment = 1,
    NeighborhoodMax = 2,
    NeighborhoodSum = 3,
    Neighbor = 4,
    NeighborValue = 5,
    Heard = 6,
    Physical = 7,
    Global = 8,
    NeighborhoodCount = 9,
};

/// Which side of a transaction a class takes: the initiator starts it, the responder answers.
enum class TransactionRole : std::uint8_t { Initiator = 1, Responder = 2 };

/// What a side's reserved units become when the sides part midway: taken out (`Loss`) or kept (`Doubling`).
enum class TransactionMode : std::uint8_t { Loss = 0, Doubling = 1 };

/**
 * @brief One side of a transaction as its class registered it (partial-root runtime): its type, role, failure mode,
 * how long it waits, the other side's class, its legs and the data the initiator sends.
 *
 * A leg names this side's field: `gives` when the units leave it, otherwise they arrive in it. It moves its literal
 * `amount`, or the data word `datum` (from 1) says how many; an `up_to` leg moves as much as fits, at most that word,
 * which then holds what moved. Legs keep their declaration order on both sides. See
 * tet/docs/neighborhood-interactions.md#transactions.
 */
struct TransactionSide {
    struct Leg {
        std::uint8_t field = 0;
        std::uint32_t amount = 0;
        bool gives = false;
        std::uint8_t datum = 0;
        bool up_to = false;
    };

    struct Datum {
        std::uint32_t min = 0;
        std::uint32_t max = 0;
    };

    std::uint8_t type = 0;
    TransactionRole role = TransactionRole::Initiator;
    TransactionMode mode = TransactionMode::Loss;
    std::uint32_t give_up_ms = 0;
    std::uint32_t counterpart_class = 0; ///< The package class index of the other side.
    std::uint8_t leg_count = 0;
    std::array<Leg, device_limits::transaction_legs> legs{};
    std::uint8_t data_count = 0;
    std::array<Datum, device_limits::transaction_data> data{};

    std::span<const Leg> leg_list() const {
        return std::span(legs).first(leg_count);
    }

    /// Bytes of its data, each value at its width.
    std::size_t data_bytes() const {
        std::size_t out = 0;

        for (std::size_t i = 0; i < data_count; ++i)
            out += value_width(data[i].max);

        return out;
    }

    /// The units `leg` moves, with `data` the transaction's data at their widths.
    std::uint32_t units(const Leg& leg, std::span<const std::uint8_t> data) const {
        const auto at = datum(leg);
        return !leg.datum                   ? leg.amount
               : at.offset + at.width <= data.size() ? static_cast<std::uint32_t>(load_value(data, at))
                                                     : 0;
    }

    /// Sets the units `leg` moves to `units`, in its data word in `data`.
    void set_units(const Leg& leg, std::span<std::uint8_t> data, std::uint32_t units) const {
        const auto at = datum(leg);

        if (leg.datum && at.offset + at.width <= data.size())
            store_value(data, at, units);
    }

    /// Whether the other side gives anything, so that it holds an escrow until this side confirms.
    bool receives() const {
        return std::any_of(legs.begin(), legs.begin() + leg_count, [](const Leg& leg) { return !leg.gives; });
    }

    /// Whether this side gives anything.
    bool gives() const {
        return std::any_of(legs.begin(), legs.begin() + leg_count, [](const Leg& leg) { return leg.gives; });
    }

    /// Where `leg`'s data word lies in the data, or nowhere (width 0).
    Placement datum(const Leg& leg) const {
        Placement at{};

        for (std::size_t i = 0; leg.datum && i < data_count && i < leg.datum; ++i) {
            at.offset = static_cast<std::uint16_t>(at.offset + at.width);
            at.width = value_width(data[i].max);
        }

        return leg.datum && leg.datum <= data_count ? at : Placement{};
    }
};

enum class Reason : std::uint8_t { None, DependencyCheck, Late };
struct ExecutionContext {
    OperationId id{};
    std::uint32_t timestamp = 0;
    bool late = false;
    Reason reason = Reason::None;
    std::uint32_t epoch = 0;
    /// The device that made the event and the one whose state it changes: a full root's histories number them in the
    /// run (the root 1, owners from 2); a partial root's devices and a host's cards use their 6-byte ids.
    DeviceId origin_identity = 0;
    DeviceId owner_identity = 0;
    /// Partial-root runtime, by state field: the units the device's open transactions reserve to give, which its own
    /// rules may not spend, and the room they reserve for units to come, which its own rules may not fill
    /// (tet/docs/neighborhood-interactions.md#the-transaction-protocol). Empty: none.
    std::span<const std::uint32_t> outgoing{};
    std::span<const std::uint32_t> incoming{};
    /// Partial-root runtime: in a transaction's rules, the other side's id (`counterpart` in the rules); else 0.
    DeviceId counterpart = 0;
    /// Partial-root runtime: a write past its field's bounds fails the action instead of clamping, where a
    /// transaction's other side can still be refused.
    bool exact = false;
};

struct Watermark {
    Origin origin = 0;
    std::uint32_t sequence = 0;
    std::uint32_t timestamp = 0;
    bool operator==(const Watermark&) const = default;
};

template <std::size_t Members> struct Epoch {
    std::uint32_t epoch = 0;
    std::array<std::uint32_t, Members> members{};
    Origin authority = 0;
    bool operator==(const Epoch&) const = default;
};

enum class Lattice : std::uint8_t { Flag, Maximum, Counter };
enum class Authorization : std::uint8_t { None, Unconditional, Stable };

struct StableContribution {
    Authorization authorization = Authorization::None;
    Target target = no_target;
    std::uint32_t value = 0;
    Target threshold = no_target;
    std::uint32_t threshold_value = 0;
    OperationId requires_id{};
    bool operator==(const StableContribution&) const = default;
};

template <class State, class Payload> struct Application {
    State initial{};
    bool (*check)(const State&, const Payload&, const ExecutionContext&) = nullptr;
    void (*apply)(State&, const Payload&, const ExecutionContext&) = nullptr;
    void (*reconcile)(State&, const Payload&, const ExecutionContext&) = nullptr;
    std::optional<StableContribution> (*resolve_stable)(const Payload&) = nullptr;
    bool (*admit)(const State&, const Payload&, const ExecutionContext&) = nullptr;
    bool requires_initialization = false;
    // The final roster member identifies a one-owner or root/owner link.
    bool owner_scoped = false;
};

template <class Payload, std::size_t Members> struct Operation {
    OperationId id{};
    std::uint32_t timestamp = 0;
    std::array<std::uint32_t, Members> dependencies{};
    Payload payload{};
    StableContribution stable{};
    bool operator==(const Operation&) const = default;
};

template <std::size_t Members> struct Progress {
    std::array<std::uint32_t, Members> received{};
    std::uint32_t committed = 0;
    std::array<std::uint32_t, Members> sealed{};
    bool operator==(const Progress&) const = default;
};

struct Commit {
    std::uint32_t position = 0; // zero-based
    OperationId id{};
    /// The authority skipped the operation: it keeps its position and identity but never executes.
    bool discarded = false;
    bool operator==(const Commit&) const = default;
};

} // namespace bricks::tet::bayou
