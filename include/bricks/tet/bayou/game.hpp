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
};

struct Action {
    std::uint16_t field;
    Update update;
    FieldValue value;
    std::uint32_t capture = 0;
    std::uint32_t element = 0;
    std::uint32_t value_field = 0; // One-based field index, or zero to use value or capture.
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

/** Fixed application state and generated tables. Field indices are zero-based. */
template <std::size_t Fields> struct Game {
    using State = std::array<FieldValue, Fields>;

    State initial;
    std::span<const OperationDef> operations;
    std::span<const FieldBounds> bounds{};

    constexpr bool valid() const {
        if (!within_bounds(initial))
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
    constexpr bool within_bounds(const State& state) const {
        if (bounds.empty())
            return true;

        if (bounds.size() != Fields)
            return false;

        for (std::size_t field = 0; field < Fields; ++field) {
            if (state[field] < bounds[field].min || state[field] > bounds[field].max)
                return false;
        }

        return true;
    }

    constexpr bool check_operation(const State& state, const OperationDef& operation, const ExecutionContext& context,
                                   std::span<const FieldValue> payload) const {
        for (const auto& predicate : operation.predicates) {
            const auto value = operand(state, operation, predicate, context, payload);
            if (!value || !matches(state[predicate.field], predicate.comparison, *value))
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

        if (item.capture == 0)
            return item.element == 0;

        const auto* descriptor = find_capture(captures, item.capture);
        return item.value_field == 0 && descriptor && item.element < descriptor->count;
    }

    template <class Operand>
    static constexpr std::optional<FieldValue> operand(const State& state, const OperationDef& operation,
                                                       const Operand& item, const ExecutionContext& context,
                                                       std::span<const FieldValue> payload) {
        if (!valid_operand(item, operation.captures))
            return std::nullopt;

        if (item.capture != 0)
            return capture_value(operation.code, *find_capture(operation.captures, item.capture), item.element, context,
                                 payload);

        return item.value_field == 0 ? item.value : state[item.value_field - 1];
    }

    static constexpr bool matches(FieldValue field, Compare comparison, FieldValue value) {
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

            const auto value = *result;
            auto& field = state[action.field];
            switch (action.update) {
            case Update::Set:
                field = value;
                break;
            case Update::Add:
                if (value > std::numeric_limits<FieldValue>::max() - field)
                    return false;

                field += value;
                break;
            case Update::Subtract:
                if (value > field)
                    return false;

                field -= value;
                break;
            case Update::SubtractClamped: {
                const auto min = bounds.empty() ? FieldValue{0} : bounds[action.field].min;
                field = field <= min || value >= field - min ? min : field - value;
                break;
            }

            case Update::AddClamped: {
                const auto max = bounds.empty() ? std::numeric_limits<FieldValue>::max() : bounds[action.field].max;
                field = field >= max || value >= max - field ? max : field + value;
                break;
            }

            case Update::Maximum:
                if (value > field)
                    field = value;

                break;
            case Update::Minimum:
                if (value < field)
                    field = value;

                break;
            default:
                return false;
            }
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

/** Bind static tables to an initial state resolved at setup or recovered from the journal. */
template <const auto& Operations, const auto& Bounds, std::size_t Words = 1, std::size_t Fields>
constexpr auto game_application(const std::array<FieldValue, Fields>& initial) {
    return detail::bind_game_application<[](const auto& state) { return Game<Fields>{state, Operations, Bounds}; },
                                         Words>(initial);
}

} // namespace bricks::tet::bayou
