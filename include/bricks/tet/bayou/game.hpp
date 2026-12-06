#pragma once

#include "bricks/tet/bayou/random.hpp"
#include "bricks/tet/bayou/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace bricks::tet::bayou {

using FieldValue = std::uint32_t;

struct FieldBounds {
    FieldValue min = 0;
    FieldValue max = std::numeric_limits<FieldValue>::max();
};

enum class Compare : std::uint8_t { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };
enum class Update : std::uint8_t { Set, Add, Subtract, Maximum, Minimum, SubtractClamped, AddClamped };

struct Predicate {
    std::uint16_t field;
    Compare comparison;
    FieldValue value;
    std::uint32_t value_field = 0; // One-based field index, or zero to use value.
    std::uint32_t capture = 0;
    std::uint32_t element = 0;
    bool self = false; ///< The operand is the device's own id (`ExecutionContext::owner_identity`).
};

struct Action {
    std::uint16_t field;
    Update update;
    FieldValue value;
    std::uint32_t capture = 0;
    std::uint32_t element = 0;
    std::uint32_t value_field = 0; // One-based field index, or zero to use value or capture.
    bool self = false;             ///< The operand is the device's own id (`ExecutionContext::owner_identity`).
};

inline constexpr std::size_t max_random_captures = 32;
inline constexpr std::size_t max_random_elements = 64;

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

struct OperationDef {
    std::uint32_t code;
    std::span<const Predicate> predicates;
    std::span<const Action> apply;
    std::span<const Action> reconcile;
    StableContribution stable{};
    std::span<const RandomCapture> captures{};
    bool reject_on_submit = false;
};

/**
 * Fixed application state and generated tables. Field indices are zero-based. The state is `Bytes` bytes, each field
 * at the offset and width its `layout` gives (tet/docs/state-layout.md#packing), as the runtime backend keeps it.
 * Arithmetic is in 64 bits, checked against the field's bounds and width.
 */
template <std::size_t Fields, std::size_t Bytes = 4 * Fields> struct Game {
    using State = std::array<std::uint8_t, Bytes>;
    using Values = std::array<FieldValue, Fields>;

    State initial;
    std::span<const OperationDef> operations;
    std::span<const FieldBounds> bounds{};
    std::span<const Placement> layout{};

    /// The state holding `values`, one a field, at `layout`'s places; nothing if a value does not fit its width.
    static constexpr std::optional<State> pack(const Values& values, std::span<const Placement> layout) {
        if (!valid_layout(layout))
            return std::nullopt;

        State state{};
        for (std::size_t field = 0; field < Fields; ++field) {
            if (!store_value(state, layout[field], values[field]))
                return std::nullopt;
        }

        return state;
    }

    /// `pack` for this game's layout; throws if a value does not fit, as only tests and setup call it.
    constexpr State state(const Values& values) const {
        const auto packed = pack(values, layout);
        if (!packed)
            throw std::out_of_range("a field value does not fit its width");

        return *packed;
    }

    /// Field `field` of `state`.
    constexpr std::uint64_t value(const State& state, std::size_t field) const {
        return load_value(state, layout[field]);
    }

    constexpr bool valid() const {
        if (!valid_layout(layout) || !within_bounds(initial))
            return false;

        std::uint32_t previous = 0;
        for (const auto& operation : operations) {
            if (operation.code <= previous || !valid_captures(operation.captures) ||
                !valid_actions(operation.apply, operation.captures) ||
                !valid_actions(operation.reconcile, operation.captures))
                return false;

            if (!valid_stable_layout(operation))
                return false;

            for (const auto& predicate : operation.predicates) {
                if (!valid_operand(predicate, operation.captures) || predicate.comparison > Compare::GreaterEqual)
                    return false;
            }

            previous = operation.code;
        }

        return true;
    }

    constexpr const OperationDef* find(std::uint32_t code) const {
        std::size_t begin = 0;
        std::size_t end = operations.size();
        while (begin < end) {
            const auto middle = begin + (end - begin) / 2;
            const auto& operation = operations[middle];
            if (operation.code == code)
                return &operation;

            if (operation.code < code)
                begin = middle + 1;
            else
                end = middle;
        }

        return nullptr;
    }

    /** A failed predicate or unrepresentable result takes the reconciliation path. */
    constexpr bool check(const State& state, std::uint32_t code, const ExecutionContext& context = {},
                         std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) && check_operation(state, *operation, context, payload);
    }

    constexpr bool admit(const State& state, std::uint32_t code, const ExecutionContext& context = {},
                         std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               (!operation->reject_on_submit || check_operation(state, *operation, context, payload));
    }

    constexpr bool apply(State& state, std::uint32_t code, const ExecutionContext& context = {},
                         std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               execute(state, *operation, operation->apply, context, payload);
    }

    /** Reconciliation is atomic. An unrepresentable result leaves state unchanged. */
    constexpr bool reconcile(State& state, std::uint32_t code, const ExecutionContext& context = {},
                             std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               execute(state, *operation, operation->reconcile, context, payload);
    }

    /** Validate the payload: the operation code, then the recorded values in their ranges, then zeros. */
    static constexpr bool valid_payload(const OperationDef& operation, std::span<const std::uint8_t> payload) {
        if (!valid_captures(operation.captures) || !valid_stable_layout(operation))
            return false;

        const auto bytes = recorded_bytes(operation.captures);
        if (payload.empty())
            return bytes == 0;

        if (payload.front() != operation.code || 1 + bytes > payload.size())
            return false;

        for (const auto& descriptor : operation.captures) {
            for (std::uint32_t i = 0; descriptor.recorded && i < descriptor.count; ++i) {
                const auto value = load_value(payload.subspan(1), descriptor.at(i));
                if (value < descriptor.min || value > descriptor.max)
                    return false;
            }
        }

        for (const auto value : payload.subspan(1 + bytes)) {
            if (value != 0)
                return false;
        }

        return true;
    }

    /// `operation`'s payload with `inputs`, its recorded values in order; nothing if they do not fit.
    template <std::size_t PayloadBytes>
    static constexpr std::optional<std::array<std::uint8_t, PayloadBytes>>
    payload(const OperationDef& operation, std::span<const std::uint64_t> inputs) {
        std::array<std::uint8_t, PayloadBytes> out{static_cast<std::uint8_t>(operation.code)};
        const auto values = std::span(out).subspan(1);
        std::size_t next = 0;

        for (const auto& descriptor : operation.captures) {
            for (std::uint32_t i = 0; descriptor.recorded && i < descriptor.count; ++i, ++next) {
                if (next == inputs.size() || descriptor.at(i).offset + descriptor.width() > values.size() ||
                    !store_value(values, descriptor.at(i), inputs[next]))
                    return std::nullopt;
            }
        }

        if (next != inputs.size() || !valid_payload(operation, out))
            return std::nullopt;

        return out;
    }

    constexpr std::optional<std::uint64_t> capture(std::uint32_t code, std::uint32_t capture_code, std::uint32_t index,
                                                const ExecutionContext& context,
                                                std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        if (!operation || !valid_payload(*operation, payload))
            return std::nullopt;

        const auto* descriptor = find_capture(operation->captures, capture_code);
        if (!descriptor || index >= descriptor->count)
            return std::nullopt;

        return capture_value(code, *descriptor, index, context, payload);
    }

    constexpr bool capture_list(std::uint32_t code, std::uint32_t capture_code, std::span<FieldValue> output,
                                const ExecutionContext& context, std::span<const std::uint8_t> payload = {}) const {
        const auto* operation = find(code);
        if (!operation || !valid_payload(*operation, payload))
            return false;

        const auto* descriptor = find_capture(operation->captures, capture_code);
        if (!descriptor || output.size() != descriptor->count || (!descriptor->recorded && context.id.sequence == 0))
            return false;

        for (std::uint32_t index = 0; index < descriptor->count; ++index)
            output[index] = *capture_value(code, *descriptor, index, context, payload);

        return true;
    }

  private:
    /// One place a field within the state, each 1, 2, 4 or 6 bytes wide.
    static constexpr bool valid_layout(std::span<const Placement> layout) {
        if (layout.size() != Fields)
            return false;

        for (const auto& at : layout) {
            if ((at.width != 1 && at.width != 2 && at.width != 4 && at.width != 6) || at.offset + at.width > Bytes)
                return false;
        }

        return true;
    }

    constexpr bool within_bounds(const State& state) const {
        if (bounds.empty())
            return true;

        if (bounds.size() != Fields)
            return false;

        for (std::size_t field = 0; field < Fields; ++field) {
            // A device id field's range is its 6 bytes, which its word bounds cannot state.
            if (layout[field].width == device_id_bytes)
                continue;

            const auto held = value(state, field);
            if (held < bounds[field].min || held > bounds[field].max)
                return false;
        }

        return true;
    }

    constexpr bool check_operation(const State& state, const OperationDef& operation, const ExecutionContext& context,
                                   std::span<const std::uint8_t> payload) const {
        for (const auto& predicate : operation.predicates) {
            const auto operand_value = operand(state, operation, predicate, context, payload);
            if (!operand_value || !matches(value(state, predicate.field), predicate.comparison, *operand_value))
                return false;
        }

        auto candidate = state;
        return run(candidate, state, operation, operation.apply, context, payload);
    }

    static constexpr const RandomCapture* find_capture(std::span<const RandomCapture> captures, std::uint32_t code) {
        for (const auto& descriptor : captures) {
            if (descriptor.code == code)
                return &descriptor;
        }

        return nullptr;
    }

    static constexpr bool valid_captures(std::span<const RandomCapture> captures) {
        if (captures.size() > max_random_captures)
            return false;

        std::size_t elements = 0;
        std::size_t end = 0;
        for (std::size_t index = 0; index < captures.size(); ++index) {
            const auto& descriptor = captures[index];
            if (descriptor.code == 0 || descriptor.min > descriptor.max || descriptor.count == 0 ||
                descriptor.count > max_random_elements - elements ||
                find_capture(captures.first(index), descriptor.code) ||
                (!descriptor.recorded && descriptor.max > 0xffff'ffffu))
                return false;

            elements += descriptor.count;
            if (descriptor.recorded) {
                if (descriptor.offset != end)
                    return false;

                end += std::size_t{descriptor.count} * descriptor.width();
            }
        }

        return true;
    }

    static constexpr std::size_t recorded_bytes(std::span<const RandomCapture> captures) {
        std::size_t bytes = 0;
        for (const auto& capture : captures) {
            if (capture.recorded)
                bytes += std::size_t{capture.count} * capture.width();
        }

        return bytes;
    }

    static constexpr bool valid_stable_layout(const OperationDef& operation) {
        // An explicitly unconditional contribution is independent of tentative
        // application state. Recorded observations cannot authorize contributions.
        if (operation.stable.authorization != Authorization::None && recorded_bytes(operation.captures) != 0)
            return false;

        return operation.stable.threshold == no_target ||
               (operation.predicates.empty() && operation.apply.empty() && operation.reconcile.empty());
    }

    static constexpr std::optional<std::uint64_t> capture_value(std::uint32_t code, const RandomCapture& descriptor,
                                                                std::uint32_t index, const ExecutionContext& context,
                                                                std::span<const std::uint8_t> payload) {
        if (descriptor.recorded)
            return load_value(payload.subspan(1), descriptor.at(index));

        if (context.id.sequence == 0)
            return std::nullopt;

        return detail::bounded_capture(detail::capture_word(context, code, descriptor.code, index), descriptor.min,
                                       static_cast<std::uint32_t>(descriptor.max));
    }

    static constexpr bool valid_actions(std::span<const Action> actions, std::span<const RandomCapture> captures) {
        for (const auto& action : actions) {
            if (!valid_operand(action, captures) || action.update > Update::AddClamped)
                return false;
        }

        return true;
    }

    template <class Operand>
    static constexpr bool valid_operand(const Operand& item, std::span<const RandomCapture> captures) {
        if (item.field >= Fields || item.value_field > Fields)
            return false;

        if (item.self)
            return item.capture == 0 && item.element == 0 && item.value_field == 0;

        if (item.capture == 0)
            return item.element == 0;

        const auto* descriptor = find_capture(captures, item.capture);
        return item.value_field == 0 && descriptor && item.element < descriptor->count;
    }

    template <class Operand>
    constexpr std::optional<std::uint64_t> operand(const State& state, const OperationDef& operation,
                                                   const Operand& item, const ExecutionContext& context,
                                                   std::span<const std::uint8_t> payload) const {
        if (!valid_operand(item, operation.captures))
            return std::nullopt;

        if (item.self)
            return context.owner_identity;

        if (item.capture != 0)
            return capture_value(operation.code, *find_capture(operation.captures, item.capture), item.element, context,
                                 payload);

        return item.value_field == 0 ? item.value : value(state, item.value_field - 1);
    }

    static constexpr bool matches(std::uint64_t field, Compare comparison, std::uint64_t value) {
        switch (comparison) {
        case Compare::Equal:
            return field == value;
        case Compare::NotEqual:
            return field != value;
        case Compare::Less:
            return field < value;
        case Compare::LessEqual:
            return field <= value;
        case Compare::Greater:
            return field > value;
        case Compare::GreaterEqual:
            return field >= value;
        }

        return false;
    }

    /// Applies `actions` to `state` in order; their operands read `before`, the state before the event (atomic events).
    constexpr bool run(State& state, const State& before, const OperationDef& operation,
                       std::span<const Action> actions, const ExecutionContext& context,
                       std::span<const std::uint8_t> payload) const {
        if (!bounds.empty() && bounds.size() != Fields)
            return false;

        for (const auto& action : actions) {
            const auto result = operand(before, operation, action, context, payload);
            if (!result)
                return false;

            const auto amount = *result;
            const auto at = layout[action.field];
            const auto field = load_value(state, at);
            const auto width_max = std::numeric_limits<std::uint64_t>::max() >> (64 - 8 * at.width);
            std::uint64_t next = field;
            switch (action.update) {
            case Update::Set:
                next = amount;
                break;
            case Update::Add:
                if (amount > width_max - field)
                    return false;

                next = field + amount;
                break;
            case Update::Subtract:
                if (amount > field)
                    return false;

                next = field - amount;
                break;
            case Update::SubtractClamped: {
                const std::uint64_t min = bounds.empty() ? 0 : bounds[action.field].min;
                next = field <= min || amount >= field - min ? min : field - amount;
                break;
            }

            case Update::AddClamped: {
                const auto max = bounds.empty() ? width_max : bounds[action.field].max;
                next = field >= max || amount >= max - field ? max : field + amount;
                break;
            }

            case Update::Maximum:
                next = std::max(field, amount);
                break;
            case Update::Minimum:
                next = std::min(field, amount);
                break;
            default:
                return false;
            }

            // A value its width cannot hold is outside the field's range too.
            if (!store_value(state, at, next))
                return false;
        }

        return within_bounds(state);
    }

    constexpr bool execute(State& state, const OperationDef& operation, std::span<const Action> actions,
                           const ExecutionContext& context, std::span<const std::uint8_t> payload) const {
        auto candidate = state;
        if (!run(candidate, state, operation, actions, context, payload))
            return false;

        state = candidate;
        return true;
    }
};

namespace detail {

template <auto MakeDefinition, std::size_t PayloadBytes, class State>
constexpr auto bind_game_application(const State& initial) {
    static_assert(PayloadBytes > 0);
    using Payload = std::array<std::uint8_t, PayloadBytes>;
    return Application<State, Payload>{
        initial,
        [](const State& state, const Payload& payload, const ExecutionContext& context) {
            return MakeDefinition(state).check(state, payload.front(), context, payload);
        },
        [](State& state, const Payload& payload, const ExecutionContext& context) {
            if (!MakeDefinition(state).apply(state, payload.front(), context, payload))
                throw std::overflow_error("Bayou apply cannot represent the resulting field values");
        },
        [](State& state, const Payload& payload, const ExecutionContext& context) {
            // The operation remains in the history even when its fallback
            // cannot change the bounded application state.
            (void)MakeDefinition(state).reconcile(state, payload.front(), context, payload);
        },
        [](const Payload& payload) -> std::optional<StableContribution> {
            const auto& game = MakeDefinition(State{});
            if (const auto* operation = game.find(payload.front());
                operation && game.valid_payload(*operation, payload))
                return operation->stable;

            return std::nullopt;
        },
        [](const State& state, const Payload& payload, const ExecutionContext& context) {
            return MakeDefinition(state).admit(state, payload.front(), context, payload);
        },
    };
}

} // namespace detail

/**
 * Bind a generated table to the native replica. A payload is `PayloadBytes` bytes: the operation code, then its
 * recorded values at their widths.
 */
template <const auto& Definition, std::size_t PayloadBytes = 1> constexpr auto game_application() {
    static_assert(Definition.valid(), "Invalid generated Bayou game tables");
    return detail::bind_game_application<[](const auto&) -> const auto& { return Definition; }, PayloadBytes>(
        Definition.initial);
}

/**
 * Bind static tables to an initial state resolved at setup or recovered from the journal: one field a bound, each at
 * its place in `Layout`.
 */
template <const auto& Operations, const auto& Bounds, std::size_t PayloadBytes, const auto& Layout, std::size_t Bytes>
constexpr auto game_application(const std::array<std::uint8_t, Bytes>& initial) {
    constexpr auto fields = std::tuple_size_v<std::remove_cvref_t<decltype(Bounds)>>;
    return detail::bind_game_application<
        [](const auto& state) { return Game<fields, Bytes>{state, Operations, Bounds, Layout}; }, PayloadBytes>(
        initial);
}

} // namespace bricks::tet::bayou
