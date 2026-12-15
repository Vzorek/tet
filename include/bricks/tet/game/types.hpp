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
#include <vector>

namespace bricks::tet::bayou {

using Origin = std::uint8_t;
using Target = std::uint8_t;
using TimePoint = std::uint32_t;
inline constexpr Target no_target = 0xff;

/// Where a value lies in a class's state bytes or a record's values: its offset and width, 1, 2, 4 or 6 bytes, little
/// endian (docs/storage.md).
struct Placement {
    std::uint16_t offset = 0;
    std::uint8_t width = 0;
};

/// Bytes of a value whose declared maximum is `max`: 1, 2 or 4, or a device id's 6 (docs/storage.md).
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

/// A param the organizer may change during a session (docs/rules.md), as the root class gives it.
struct RuntimeParam {
    std::string name;
    std::uint8_t event = 0; ///< The root class's event that changes it, its only input the value.
    std::uint8_t type = 0;  ///< The timeline event it pushes, its only data the value.
    FieldValue start = 0;   ///< Its value until a first change.
    FieldBounds bounds{};
};

/**
 * An event's capture: `count` values drawn at random, or recorded in its payload, each at the width its declared
 * maximum needs, a device id's (2⁴⁸ − 1) six bytes (docs/storage.md).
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
enum class LvarKind : std::uint8_t { Flag = 0, Max = 1, Counter = 2 };

/**
 * What a recorded read takes (`observe`): an LVar's value, the max or sum over the neighbours in a range, or their
 * number, the owner id a neighbor binding bound (`Neighbor`, 0 for none), a value the bound neighbor advertised (`NeighborValue`), or the game
 * time at which another read's value was heard (`Heard`), or a physical value the device's poll function reported
 * (`Physical`). See docs/rules.md and #physical-state.
 * A game with a full root also records a shared value as this device shows it (`Global`); see docs/state.md.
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

/// What a side that cannot tell how its trade ended (given up or abandoned) makes of what it held back: none of it, as if
/// the trade failed (`AssumeFailed`), or all of it, as if it succeeded (`AssumeSucceeded`) (docs/rules.md#transactions).
enum class TransactionMode : std::uint8_t { AssumeFailed = 0, AssumeSucceeded = 1 };

/**
 * @brief One side of a transaction as its class registered it (partial-root runtime): its type, role, failure mode,
 * how long it waits, the other side's class, whether the response writes, the data the initiator sends, and its two messages: the offer
 * the initiator sends with the data and the answer the responder sends with its accept.
 *
 * The transaction's words are its data, then its offer, then its answer, each value at its width. A message entry that
 * passes a field of its sender on names it (`Datum::field`, the index + 1), so that the sender sends it with its open
 * reservations applied. A transfer is a write in each half, its amount carried by a message: there is no native move.
 * An initiator whose request reads the answer tests it again at the accept (`checked`); one whose amounts read
 * it (`late`) reserves at the start only what it knows then, its amounts at the answer entries' minimums, and makes
 * the true amounts when the accept comes, in the step that settles. See docs/rules.md.
 */
struct TransactionSide {
    struct Datum {
        std::uint32_t min = 0;
        std::uint32_t max = 0;
        std::uint8_t field = 0; ///< A message entry that passes a field of its sender on: its index + 1; else 0.
    };

    std::uint8_t type = 0;
    TransactionRole role = TransactionRole::Initiator;
    TransactionMode mode = TransactionMode::AssumeFailed;
    std::uint32_t give_up_ms = 0;
    std::uint32_t counterpart_class = 0; ///< The package class index of the other side.
    bool writes = false; ///< The response writes something, which it holds back until the initiator confirms.
    std::uint8_t data_count = 0;
    std::array<Datum, device_limits::transaction_data> data{};
    std::uint8_t offer_count = 0;
    std::array<Datum, device_limits::transaction_message> offer{};
    std::uint8_t answer_count = 0;
    std::array<Datum, device_limits::transaction_message> answer{};
    bool late = false; ///< An initiator's: its request's action takes amounts from the answer.

    std::span<const Datum> data_list() const {
        return std::span(data).first(data_count);
    }

    std::span<const Datum> offer_list() const {
        return std::span(offer).first(offer_count);
    }

    std::span<const Datum> answer_list() const {
        return std::span(answer).first(answer_count);
    }

    /// Bytes of `list`, each value at its width.
    static std::size_t bytes(std::span<const Datum> list) {
        std::size_t out = 0;

        for (const auto& datum : list)
            out += value_width(datum.max);

        return out;
    }

    /// Bytes of its data, each value at its width.
    std::size_t data_bytes() const {
        return bytes(data_list());
    }

    std::size_t offer_bytes() const {
        return bytes(offer_list());
    }

    std::size_t answer_bytes() const {
        return bytes(answer_list());
    }

    /// Bytes of what an offer carries: the data, then the offer.
    std::size_t sent_bytes() const {
        return data_bytes() + offer_bytes();
    }

    /// Bytes of all its words: the data, the offer, then the answer.
    std::size_t word_bytes() const {
        return sent_bytes() + answer_bytes();
    }

    /// Word `index` (from 1) of data, offer and answer, in that order; nothing past them.
    std::optional<Datum> word(std::size_t index) const {
        if (index == 0)
            return std::nullopt;

        if (index <= data_count)
            return data[index - 1];

        if (index <= std::size_t{data_count} + offer_count)
            return offer[index - 1 - data_count];

        if (index <= std::size_t{data_count} + offer_count + answer_count)
            return answer[index - 1 - data_count - offer_count];

        return std::nullopt;
    }

    /// Whether word `index` (from 1) is an entry of the answer.
    bool in_answer(std::size_t index) const {
        return index > std::size_t{data_count} + offer_count && word(index).has_value();
    }

    /// Where word `index` (from 1) lies in the words, or nowhere (width 0).
    Placement place(std::size_t index) const {
        Placement at{};

        for (std::size_t i = 1; i <= index; ++i) {
            const auto found = word(i);

            if (!found)
                return {};

            at.offset = static_cast<std::uint16_t>(at.offset + at.width);
            at.width = value_width(found->max);
        }

        return index ? at : Placement{};
    }

    /// Whether the initiator's request reads the answer, so that it may decline at the accept.
    bool checked() const {
        return answer_count != 0;
    }

    /**
     * Whether the responder holds its part back until the initiator says how it ended: when its response writes
     * anything, and when the initiator may decline. Then the initiator always answers its accept.
     */
    bool responder_holds() const {
        return checked() || writes;
    }
};

/**
 * @brief One write of a rule to a value that is not an amount (partial-root runtime): a field set whole (a device id, a
 * Flag, a timer's due time), a Flag or Max component raised, or a container changed. `JsGame` tells each to
 * `Effects::wrote`, so that a transaction's held response can make it again when its part settles (docs/rules.md).
 * `target` is the value's index (`JsGame::value`) for `Set`, `Raise` and `Max`, the container's for the others; `at`
 * the element of a `Put`.
 */
struct Write {
    enum class Kind : std::uint8_t { Set = 0, Raise = 1, Max = 2, Append = 3, Pop = 4, Clear = 5, Put = 6 };

    Kind kind = Kind::Set;
    std::uint8_t target = 0;
    std::uint8_t at = 0;
    std::uint64_t value = 0;

    bool operator==(const Write&) const = default;
};

/**
 * @brief The states a rule's tests must also hold on (partial-root runtime): its device's state as it is, with each
 * combination of the writes its open transactions hold back made, but the numbers', which their reservation bounds
 * instead (docs/rules.md#transactions). `make` writes outcome `index`, from 0 below `count`, into `state`.
 */
class Outcomes {
  public:
    virtual ~Outcomes() = default;
    virtual std::size_t count() const = 0;
    virtual void make(std::size_t index, std::span<std::uint8_t> state) const = 0;
};

/**
 * @brief A timeline event a device holds beyond applying it (docs/sessions.md#lasting-events): a lasting one that has
 * started and not ended, or one prepared ahead that waits for its time (`started` false). `number` is its place among
 * the timeline's game events, from 1; `data` its data at their widths.
 */
struct Ongoing {
    /// The most a device holds at once; the root sends no lasting or prepared event beyond `max - 8` (`Device`).
    static constexpr std::size_t max = 24;
    /// The most data bytes of a lasting or prepared event type: the build refuses more.
    static constexpr std::size_t max_data = 16;

    std::uint32_t number = 0;
    std::uint8_t type = 0;
    bool started = true;
    std::vector<std::uint8_t> data{};

    bool operator==(const Ongoing&) const = default;
};

using OngoingEvents = std::vector<Ongoing>;

enum class Reason : std::uint8_t { None, DependencyCheck, Late };
struct ExecutionContext {
    OperationId id{};
    std::uint32_t timestamp = 0;
    bool late = false;
    Reason reason = Reason::None;
    std::uint32_t epoch = 0;
    /// The device that made the event and the one whose state it changes: a full root's histories number them in the
    /// session (the root 1, owners from 2); a partial root's devices and a host's cards use their 6-byte ids.
    DeviceId origin_identity = 0;
    DeviceId owner_identity = 0;
    /// Partial-root runtime, by state field: the units the device's open transactions reserve to give, which its own
    /// rules may not spend, and the room they reserve for units to come, which its own rules may not fill
    /// (docs/architecture.md). Empty: none.
    std::span<const std::uint32_t> outgoing{};
    std::span<const std::uint32_t> incoming{};
    /// Partial-root runtime: in a transaction's rules, the other side's id (`counterpart` in the rules); else 0.
    DeviceId counterpart = 0;
    /// Partial-root runtime: a write past its field's bounds fails the action instead of clamping, where a
    /// transaction's other side can still be refused.
    bool exact = false;
    /// Partial-root runtime: the other states the rule's tests must hold on, besides the state itself; none if null.
    const Outcomes* outcomes = nullptr;
    /// The timeline events underway where the rule runs, which `.active()` reads (docs/rules.md); none if null.
    const OngoingEvents* ongoing = nullptr;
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
