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
    bool id = false;   ///< The capture is a 6-byte id in two words: its low 32 bits, then its high 16.
};

struct Action {
    std::uint16_t field;
    Update update;
    FieldValue value;
    std::uint32_t capture = 0;
    std::uint32_t element = 0;
    std::uint32_t value_field = 0; // One-based field index, or zero to use value or capture.
    bool self = false;             ///< The operand is the device's own id (`ExecutionContext::owner_identity`).
    bool id = false;               ///< The capture is a 6-byte id in two words: its low 32 bits, then its high 16.
};

inline constexpr std::size_t max_random_captures = 32;
inline constexpr std::size_t max_random_elements = 64;

struct RandomCapture {
    std::uint32_t code;
    FieldValue min;
    FieldValue max;
    std::uint32_t count;
    std::uint32_t payload_word = 0; // Zero for a random draw, otherwise the first recorded word.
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

/// A game without a layout: each field a u32 at four times its index.
inline constexpr std::array<Placement, 0> word_layout{};

/**
 * Fixed application state and generated tables. Field indices are zero-based. The state is `Bytes` bytes, each field
 * at the offset and width its `layout` gives (tet/docs/state-layout.md#packing), as the runtime backend keeps it; with
 * no layout each field is a u32 at four times its index. Arithmetic is in 64 bits, checked against the field's bounds
 * and width.
 */
template <std::size_t Fields, std::size_t Bytes = 4 * Fields> struct Game {
    using State = std::array<std::uint8_t, Bytes>;
    using Values = std::array<FieldValue, Fields>;

    State initial;
    std::span<const OperationDef> operations;
    std::span<const FieldBounds> bounds{};
    std::span<const Placement> layout{};

    /// The state holding `values`, one a field, at `layout`'s places; nothing if a value does not fit its width.
    static constexpr std::optional<State> pack(const Values& values, std::span<const Placement> layout = {}) {
        if (!valid_layout(layout))
            return std::nullopt;

        State state{};
        for (std::size_t field = 0; field < Fields; ++field) {
            if (!store_value(state, placement(layout, field), values[field]))
                return std::nullopt;
        }

        return state;
    }

    /// `pack` for this game's layout; throws if a value does not fit, as only tests and setup words call it.
    constexpr State state(const Values& values) const {
        const auto packed = pack(values, layout);
        if (!packed)
            throw std::out_of_range("a field value does not fit its width");

        return *packed;
    }

    /// Field `field` of `state`.
    constexpr std::uint64_t value(const State& state, std::size_t field) const {
        return load_value(state, placement(layout, field));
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
                         std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) && check_operation(state, *operation, context, payload);
    }

    constexpr bool admit(const State& state, std::uint32_t code, const ExecutionContext& context = {},
                         std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               (!operation->reject_on_submit || check_operation(state, *operation, context, payload));
    }

    constexpr bool apply(State& state, std::uint32_t code, const ExecutionContext& context = {},
                         std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               execute(state, *operation, operation->apply, context, payload);
    }

    /** Reconciliation is atomic. An unrepresentable result leaves state unchanged. */
    constexpr bool reconcile(State& state, std::uint32_t code, const ExecutionContext& context = {},
                             std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        return operation && valid_payload(*operation, payload) &&
               execute(state, *operation, operation->reconcile, context, payload);
    }

    /** Validate the operation code, recorded inputs and canonical zero padding. */
    static constexpr bool valid_payload(const OperationDef& operation, std::span<const FieldValue> payload) {
        if (!valid_captures(operation.captures) || !valid_stable_layout(operation))
            return false;

        const auto words = recorded_words(operation.captures);
        if (payload.empty())
            return words == 0;

        if (payload.front() != operation.code || words >= payload.size())
            return false;

        for (const auto& descriptor : operation.captures) {
            if (descriptor.payload_word == 0)
                continue;

            for (const auto value : payload.subspan(descriptor.payload_word, descriptor.count)) {
                if (value < descriptor.min || value > descriptor.max)
                    return false;
            }
        }

        for (const auto value : payload.subspan(words + 1)) {
            if (value != 0)
                return false;
        }

        return true;
    }

    constexpr std::optional<FieldValue> capture(std::uint32_t code, std::uint32_t capture_code, std::uint32_t index,
                                                const ExecutionContext& context,
                                                std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        if (!operation || !valid_payload(*operation, payload))
            return std::nullopt;

        const auto* descriptor = find_capture(operation->captures, capture_code);
        if (!descriptor || index >= descriptor->count)
            return std::nullopt;

        return capture_value(code, *descriptor, index, context, payload);
    }

    constexpr bool capture_list(std::uint32_t code, std::uint32_t capture_code, std::span<FieldValue> output,
                                const ExecutionContext& context, std::span<const FieldValue> payload = {}) const {
        const auto* operation = find(code);
        if (!operation || !valid_payload(*operation, payload))
            return false;

        const auto* descriptor = find_capture(operation->captures, capture_code);
        if (!descriptor || output.size() != descriptor->count ||
            (descriptor->payload_word == 0 && context.id.sequence == 0))
            return false;

        for (std::uint32_t index = 0; index < descriptor->count; ++index)
            output[index] = *capture_value(code, *descriptor, index, context, payload);

        return true;
    }

  private:
    static constexpr Placement placement(std::span<const Placement> layout, std::size_t field) {
        return layout.empty() ? Placement{.offset = static_cast<std::uint8_t>(4 * field), .width = 4} : layout[field];
    }

    /// None, or one place a field within the state, each 1, 2, 4 or 6 bytes wide.
    static constexpr bool valid_layout(std::span<const Placement> layout) {
        if (layout.empty())
            return 4 * Fields <= Bytes;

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
            if (placement(layout, field).width == device_id_bytes)
                continue;

            const auto held = value(state, field);
            if (held < bounds[field].min || held > bounds[field].max)
                return false;
        }

        return true;
    }

    constexpr bool check_operation(const State& state, const OperationDef& operation, const ExecutionContext& context,
                                   std::span<const FieldValue> payload) const {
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
        std::size_t payload_end = 0;
        for (std::size_t index = 0; index < captures.size(); ++index) {
            const auto& descriptor = captures[index];
            if (descriptor.code == 0 || descriptor.min > descriptor.max || descriptor.count == 0 ||
                descriptor.count > max_random_elements - elements ||
                find_capture(captures.first(index), descriptor.code))
                return false;

            elements += descriptor.count;
            if (descriptor.payload_word != 0) {
                if (descriptor.payload_word != payload_end + 1)
                    return false;

                payload_end += descriptor.count;
            }
        }

        return true;
    }

    static constexpr std::size_t recorded_words(std::span<const RandomCapture> captures) {
        std::size_t words = 0;
        for (const auto& capture : captures) {
            if (capture.payload_word != 0)
                words += capture.count;
        }

        return words;
    }

    static constexpr bool valid_stable_layout(const OperationDef& operation) {
        // An explicitly unconditional contribution is independent of tentative
        // application state. Recorded observations cannot authorize contributions.
        if (operation.stable.authorization != Authorization::None && recorded_words(operation.captures) != 0)
            return false;

        return operation.stable.threshold == no_target ||
               (operation.predicates.empty() && operation.apply.empty() && operation.reconcile.empty());
    }

    static constexpr std::optional<FieldValue> capture_value(std::uint32_t code, const RandomCapture& descriptor,
                                                             std::uint32_t index, const ExecutionContext& context,
                                                             std::span<const FieldValue> payload) {
        if (descriptor.payload_word != 0)
            return payload[descriptor.payload_word + index];

        if (context.id.sequence == 0)
            return std::nullopt;

        return detail::bounded_capture(detail::capture_word(context, code, descriptor.code, index), descriptor.min,
                                       descriptor.max);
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
        return item.value_field == 0 && descriptor && item.element < descriptor->count &&
               (!item.id || (item.element == 0 && descriptor->count == 2));
    }

    template <class Operand>
    constexpr std::optional<std::uint64_t> operand(const State& state, const OperationDef& operation,
                                                   const Operand& item, const ExecutionContext& context,
                                                   std::span<const FieldValue> payload) const {
        if (!valid_operand(item, operation.captures))
            return std::nullopt;

        if (item.self)
            return context.owner_identity;

        if (item.capture != 0 && item.id) {
            const auto& descriptor = *find_capture(operation.captures, item.capture);
            const auto low = capture_value(operation.code, descriptor, 0, context, payload);
            const auto high = capture_value(operation.code, descriptor, 1, context, payload);
            return low && high ? std::optional(*low | std::uint64_t{*high} << 32) : std::nullopt;
        }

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
                       std::span<const FieldValue> payload) const {
        if (!bounds.empty() && bounds.size() != Fields)
            return false;

        for (const auto& action : actions) {
            const auto result = operand(before, operation, action, context, payload);
            if (!result)
                return false;

            const auto amount = *result;
            const auto at = placement(layout, action.field);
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
                           const ExecutionContext& context, std::span<const FieldValue> payload) const {
        auto candidate = state;
        if (!run(candidate, state, operation, actions, context, payload))
            return false;

        state = candidate;
        return true;
    }
};

namespace detail {

template <auto MakeDefinition, std::size_t Words, class State>
constexpr auto bind_game_application(const State& initial) {
    static_assert(Words > 0);
    using Payload = std::array<std::uint32_t, Words>;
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

/** Bind a generated table to the native replica. The first payload word is its operation code. */
template <const auto& Definition, std::size_t Words = 1> constexpr auto game_application() {
    static_assert(Definition.valid(), "Invalid generated Bayou game tables");
    return detail::bind_game_application<[](const auto&) -> const auto& { return Definition; }, Words>(
        Definition.initial);
}

/**
 * Bind static tables to an initial state resolved at setup or recovered from the journal: one field a bound, each at
 * its place in `Layout` (`word_layout`: a u32 a field).
 */
template <const auto& Operations, const auto& Bounds, std::size_t Words = 1, const auto& Layout = word_layout,
          std::size_t Bytes>
constexpr auto game_application(const std::array<std::uint8_t, Bytes>& initial) {
    constexpr auto fields = std::tuple_size_v<std::remove_cvref_t<decltype(Bounds)>>;
    return detail::bind_game_application<
        [](const auto& state) { return Game<fields, Bytes>{state, Operations, Bounds, Layout}; }, Words>(initial);
}

} // namespace bricks::tet::bayou
