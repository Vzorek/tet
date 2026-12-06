#include "bricks/tet/bayou/game.hpp"
#include "support/u32_game.hpp"
#include "bricks/tet/bayou/replica.hpp"
#include "bricks/tet/bayou/owner_link.hpp"

#include <array>

namespace {
namespace bayou = bricks::tet::bayou;
namespace test = bricks::tet::test;
using bayou::Action;
using bayou::Compare;
using bayou::OperationDef;
using bayou::Predicate;
using bayou::Update;
using Game = bayou::Game<3>;

constexpr Game::State initial = test::u32_state<3>({4, 3, 5});
constexpr std::array bounds{
    bayou::FieldBounds{.min = 0, .max = 9},
    bayou::FieldBounds{.min = 0, .max = 10},
    bayou::FieldBounds{.min = 0, .max = 10},
};
constexpr std::array predicates{Predicate{.field = 0, .comparison = Compare::Less, .value = 0, .value_field = 3}};
constexpr std::array actions{
    Action{.field = 0, .update = Update::Set, .value = 0, .capture = 0, .element = 0, .value_field = 3},
    Action{.field = 1, .update = Update::Add, .value = 0, .capture = 0, .element = 0, .value_field = 1},
};
constexpr std::array reconcile{
    Action{.field = 1, .update = Update::Set, .value = 0, .capture = 0, .element = 0, .value_field = 3}};
constexpr std::array operations{OperationDef{.code = 1,
                                             .predicates = predicates,
                                             .apply = actions,
                                             .reconcile = reconcile,
                                             .stable = {},
                                             .captures = {},
                                             .reject_on_submit = true}};
constexpr Game game{.initial = initial, .operations = operations, .bounds = bounds, .layout = test::u32_layout<3>};
static_assert(game.valid());

// Atomic events: the second action's operand reads field 0 before the event (4), not the 5 the first one wrote.
constexpr bool reads_the_supplied_state() {
    auto state = initial;
    if (!game.check(state, 1) || state != initial || !game.apply(state, 1) || state != test::u32_state<3>({5, 7, 5}))
        return false;

    if (game.admit(state, 1) || !game.reconcile(state, 1) || state != test::u32_state<3>({5, 5, 5}))
        return false;

    state = test::u32_state<3>({4, 3, 6});
    return game.admit(state, 1) && game.apply(state, 1) && state == test::u32_state<3>({6, 7, 6});
}

constexpr bool rejects_result_outside_bounds() {
    Game::State state = test::u32_state<3>({4, 7, 5});
    const auto original = state;
    return !game.check(state, 1) && !game.apply(state, 1) && state == original;
}

constexpr bool rejects_invalid_predicate_index() {
    const std::array invalid{Predicate{.field = 0, .comparison = Compare::Less, .value = 0, .value_field = 4}};
    const std::array definitions{OperationDef{.code = 1,
                                              .predicates = invalid,
                                              .apply = actions,
                                              .reconcile = {},
                                              .stable = {},
                                              .captures = {},
                                              .reject_on_submit = true}};
    const Game malformed{
        .initial = initial, .operations = definitions, .bounds = bounds, .layout = test::u32_layout<3>};
    return !malformed.valid() && !malformed.check(initial, 1) && !malformed.admit(initial, 1);
}

constexpr bool rejects_invalid_action_operand(Action invalid) {
    const std::array updates{actions[0], invalid};
    const std::array captures{bayou::RandomCapture{.code = 1, .min = 1, .max = 1, .count = 1}};
    const std::array definitions{OperationDef{.code = 1,
                                              .predicates = predicates,
                                              .apply = updates,
                                              .reconcile = updates,
                                              .stable = {},
                                              .captures = captures}};
    const Game malformed{
        .initial = initial, .operations = definitions, .bounds = bounds, .layout = test::u32_layout<3>};
    const bayou::ExecutionContext context{.id = {.origin = 0, .sequence = 1}};
    auto state = initial;
    return !malformed.valid() && !malformed.check(state, 1, context) && !malformed.apply(state, 1, context) &&
           state == initial && !malformed.reconcile(state, 1, context) && state == initial;
}

constexpr bool binds_runtime_initial_state(bayou::FieldValue source) {
    const Game::State resolved = test::u32_state<3>({4, 3, source});
    const auto application = bayou::game_application<operations, bounds, 1, test::u32_layout<3>>(resolved);
    auto state = application.initial;
    if (state != resolved || !application.admit(state, {1}, {}) || !application.check(state, {1}, {}))
        return false;

    application.apply(state, {1}, {});
    // Field 1 adds field 0's value before the event, 4.
    if (state != test::u32_state<3>({source, 3 + 4, source}) || application.admit(state, {1}, {}))
        return false;

    application.reconcile(state, {1}, {});
    return state == test::u32_state<3>({source, source, source}) &&
           application.resolve_stable({1}) == bayou::StableContribution{} && !application.resolve_stable({2});
}

static_assert(reads_the_supplied_state());
static_assert(rejects_result_outside_bounds());
static_assert(rejects_invalid_predicate_index());
static_assert(rejects_invalid_action_operand(
    {.field = 1, .update = Update::Add, .value = 0, .capture = 0, .element = 0, .value_field = 4}));
static_assert(rejects_invalid_action_operand(
    {.field = 1, .update = Update::Add, .value = 0, .capture = 1, .element = 0, .value_field = 3}));
static_assert(rejects_invalid_action_operand(
    {.field = 1, .update = Update::Add, .value = 0, .capture = 0, .element = 1, .value_field = 3}));
static_assert(binds_runtime_initial_state(6));

// Even a numeric tautology must evaluate its seeded operand: an absent event
// identity is invalid for direct Game::check/admit callers.
constexpr bool seeded_tautology_requires_event_identity() {
    const std::array captures{bayou::RandomCapture{.code = 1, .min = 0, .max = 0, .count = 1}};
    const std::array guards{Predicate{
        .field = 0, .comparison = Compare::GreaterEqual, .value = 0, .value_field = 0, .capture = 1, .element = 0}};
    const std::array updates{Action{.field = 0, .update = Update::Set, .value = 1}};
    const std::array limits{bayou::FieldBounds{.min = 0, .max = 10}};
    const std::array definitions{OperationDef{.code = 1,
                                              .predicates = guards,
                                              .apply = updates,
                                              .reconcile = {},
                                              .stable = {},
                                              .captures = captures,
                                              .reject_on_submit = true}};
    const bayou::Game<1> seeded{
        .initial = test::u32_state<1>({0}), .operations = definitions, .bounds = limits, .layout = test::u32_layout<1>};
    const bayou::ExecutionContext context{.id = {.origin = 0, .sequence = 1}};
    return seeded.valid() && !seeded.check({0}, 1) && !seeded.admit({0}, 1) && seeded.check({0}, 1, context) &&
           seeded.admit({0}, 1, context);
}

static_assert(seeded_tautology_requires_event_identity());

// A bounds-relative tautology still rejects an out-of-bounds caller state even
// when the action itself would repair it before the final range validation.
constexpr bool guard_checks_state_before_a_repair() {
    const std::array guards{Predicate{.field = 0, .comparison = Compare::GreaterEqual, .value = 2}};
    const std::array updates{Action{.field = 0, .update = Update::Set, .value = 2}};
    const std::array limits{bayou::FieldBounds{.min = 2, .max = 10}};
    const std::array definitions{OperationDef{.code = 1,
                                              .predicates = guards,
                                              .apply = updates,
                                              .reconcile = {},
                                              .stable = {},
                                              .captures = {},
                                              .reject_on_submit = true}};
    const bayou::Game<1> bounded{
        .initial = test::u32_state<1>({2}), .operations = definitions, .bounds = limits, .layout = test::u32_layout<1>};
    bayou::Game<1>::State invalid{0};
    return bounded.valid() && !bounded.check(invalid, 1) && !bounded.admit(invalid, 1) && bounded.apply(invalid, 1) &&
           invalid[0] == 2 && bounded.check(invalid, 1);
}

static_assert(guard_checks_state_before_a_repair());

constexpr std::array recorded_captures{
    bayou::RandomCapture{.code = 1, .min = 2, .max = 8, .count = 1, .recorded = true, .offset = 0},
    bayou::RandomCapture{.code = 2, .min = 1, .max = 1, .count = 1},
    bayou::RandomCapture{.code = 3, .min = 0, .max = 9, .count = 2, .recorded = true, .offset = 1},
};
constexpr std::array recorded_predicates{Predicate{
    .field = 0, .comparison = Compare::GreaterEqual, .value = 0, .value_field = 0, .capture = 1, .element = 0}};
constexpr std::array recorded_apply{Action{.field = 1, .update = Update::Set, .value = 0, .capture = 3, .element = 1},
                                    Action{.field = 1, .update = Update::Add, .value = 0, .capture = 2}};
constexpr std::array recorded_reconcile{
    Action{.field = 1, .update = Update::Set, .value = 0, .capture = 3, .element = 0}};
constexpr std::array clear_guard{Action{.field = 0, .update = Update::Set, .value = 0}};
constexpr std::array recorded_operations{
    OperationDef{.code = 1, .predicates = {}, .apply = clear_guard, .reconcile = {}},
    OperationDef{.code = 2,
                 .predicates = recorded_predicates,
                 .apply = recorded_apply,
                 .reconcile = recorded_reconcile,
                 .stable = {},
                 .captures = recorded_captures,
                 .reject_on_submit = true},
};
constexpr Game recorded_game{
    .initial = initial, .operations = recorded_operations, .bounds = bounds, .layout = test::u32_layout<3>};
constexpr auto recorded_application = bayou::game_application<recorded_game, 5>();
static_assert(sizeof(bayou::OwnerLink<25>) > 0);

constexpr bayou::StableContribution stable_flag{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr std::array invalid_stable_operations{
    OperationDef{.code = 1,
                 .predicates = recorded_predicates,
                 .apply = {},
                 .reconcile = {},
                 .stable = stable_flag,
                 .captures = recorded_captures},
    OperationDef{.code = 2,
                 .predicates = {},
                 .apply = recorded_apply,
                 .reconcile = {},
                 .stable = stable_flag,
                 .captures = recorded_captures},
    OperationDef{.code = 3,
                 .predicates = {},
                 .apply = {},
                 .reconcile = recorded_reconcile,
                 .stable = stable_flag,
                 .captures = recorded_captures},
    OperationDef{.code = 4,
                 .predicates = {},
                 .apply = {},
                 .reconcile = {},
                 .stable = stable_flag,
                 .captures = recorded_captures},
};
static_assert(!Game{
    .initial = initial, .operations = invalid_stable_operations, .bounds = bounds, .layout = test::u32_layout<3>}
                   .valid());

bool rejects_unsafe_stable_effects() {
    using Payload = std::array<std::uint8_t, 5>;
    using Replica = bayou::Replica<Game::State, Payload, 2, 16, 1>;
    constexpr auto application =
        bayou::game_application<invalid_stable_operations, bounds, 5, test::u32_layout<3>>(initial);
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {12, 34}, .authority = 0};
    auto persisted = 0;
    Replica replica(
        epoch, 0, application, {bayou::Lattice::Flag}, {},
        [](void* journal, const Replica::RecordType&, std::uint32_t) {
            ++*static_cast<int*>(journal);
            return bayou::WriteResult::Accepted;
        },
        &persisted);
    constexpr std::array payloads{
        Payload{1, 4, 6, 8},
        Payload{2, 4, 6, 8},
        Payload{3, 4, 6, 8},
        Payload{4, 4, 6, 8},
    };
    for (const auto& payload : payloads) {
        if (application.resolve_stable(payload) || replica.submit(payload, 0) != bayou::Result::Invalid)
            return false;

        const Replica::OperationType record{.id = {.origin = 1, .sequence = 1},
                                            .timestamp = 1,
                                            .dependencies = {},
                                            .payload = payload,
                                            .stable = stable_flag};
        if (replica.receive(record, 0) != bayou::Result::Invalid)
            return false;
    }

    return persisted == 0 && replica.stable_value(0) == 0;
}

bool replays_recorded_inputs() {
    using Payload = std::array<std::uint8_t, 5>;
    using Replica = bayou::Replica<Game::State, Payload, 2>;
    using Codec = bayou::PacketCodec<2, 5>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {12, 34}, .authority = 0};
    const Codec codec(epoch.epoch, recorded_application.resolve_stable);
    auto persisted = 0;
    Replica player(
        epoch, 1, recorded_application, {}, {},
        [](void* journal, const Replica::RecordType&, std::uint32_t) {
            ++*static_cast<int*>(journal);
            return bayou::WriteResult::Accepted;
        },
        &persisted);
    Replica root(epoch, 0, recorded_application);
    const Payload input{2, 4, 6, 8};
    const Payload malformed{2, 1, 6, 8};
    const Payload bad_padding{2, 4, 6, 8, 1};
    if (player.submit(malformed, 0) != bayou::Result::Invalid ||
        player.submit(bad_padding, 0) != bayou::Result::Invalid || persisted != 0 ||
        player.submit(input, 0) != bayou::Result::Applied || recorded_game.value(player.view(), 1) != 9 ||
        persisted != 1)
        return false;

    auto operation = *player.operation({.origin = 1, .sequence = 1});
    operation.payload = malformed;
    std::array<std::uint8_t, Codec::max_packet_bytes> packet{};
    const auto invalid_size = Codec(epoch.epoch).encode(operation, packet);
    if (!invalid_size || codec.decode(std::span(packet).first(*invalid_size)) ||
        root.receive(operation, 0) != bayou::Result::Invalid)
        return false;

    if (root.submit({1}, 0) != bayou::Result::Applied)
        return false;

    operation.payload = input;
    const auto size = codec.encode(operation, packet);
    if (!size)
        return false;

    const auto decoded = codec.decode(std::span(packet).first(*size));
    if (!decoded || root.receive(std::get<Replica::OperationType>(*decoded), 0) != bayou::Result::Applied ||
        player.receive(*root.operation({.origin = 0, .sequence = 1}), 0) != bayou::Result::Applied)
        return false;

    return root.view() == player.view() && player.view() == test::u32_state<3>({0, 6, 5}) &&
           player.operation({.origin = 1, .sequence = 1})->payload == input;
}

// A composite resource guard remains one operation and one transactional action.
constexpr std::array craft_guards{Predicate{.field = 0, .comparison = Compare::GreaterEqual, .value = 4},
                                  Predicate{.field = 1, .comparison = Compare::GreaterEqual, .value = 2}};
constexpr std::array craft_apply{Action{.field = 0, .update = Update::Subtract, .value = 4},
                                 Action{.field = 1, .update = Update::Subtract, .value = 2},
                                 Action{.field = 2, .update = Update::Add, .value = 1}};
constexpr std::array craft_merge{Action{.field = 0, .update = Update::SubtractClamped, .value = 4},
                                 Action{.field = 1, .update = Update::SubtractClamped, .value = 2},
                                 Action{.field = 2, .update = Update::Add, .value = 1}};
constexpr std::array drain_fuel{Action{.field = 1, .update = Update::Set, .value = 0}};
constexpr std::array craft_operations{
    OperationDef{.code = 1, .predicates = {}, .apply = drain_fuel, .reconcile = drain_fuel},
    OperationDef{.code = 2,
                 .predicates = craft_guards,
                 .apply = craft_apply,
                 .reconcile = craft_merge,
                 .stable = {},
                 .captures = {},
                 .reject_on_submit = true},
};
constexpr Game crafting{
    .initial = initial, .operations = craft_operations, .bounds = bounds, .layout = test::u32_layout<3>};
static_assert(crafting.valid());
static_assert(crafting.admit(initial, 2));
static_assert(!crafting.admit({3, 3, 5}, 2));
static_assert(!crafting.admit({4, 1, 5}, 2));

// A clamped add stops at the declared maximum as a clamped subtract stops at the minimum, and k firings of a clamped
// add of n equal one of n·k (tet/docs/neighborhood-interactions.md#bounds-and-clamps).
constexpr std::array fill_actions{Action{.field = 2, .update = Update::AddClamped, .value = 4},
                                  Action{.field = 1, .update = Update::SubtractClamped, .value = 4}};
constexpr std::array fill_twice{Action{.field = 2, .update = Update::AddClamped, .value = 8},
                                Action{.field = 1, .update = Update::SubtractClamped, .value = 8}};
constexpr std::array fill_operations{
    OperationDef{.code = 1, .predicates = {}, .apply = fill_actions, .reconcile = fill_actions},
    OperationDef{.code = 2, .predicates = {}, .apply = fill_twice, .reconcile = fill_twice},
};
constexpr Game filling{
    .initial = initial, .operations = fill_operations, .bounds = bounds, .layout = test::u32_layout<3>};
static_assert(filling.valid());

constexpr bool clamps_at_both_bounds() {
    auto state = initial;
    if (!filling.apply(state, 1) || state != test::u32_state<3>({4, 0, 9}))
        return false;

    if (!filling.apply(state, 1) || state != test::u32_state<3>({4, 0, 10}))
        return false;

    for (Game::State start :
         {test::u32_state<3>({0, 9, 0}), test::u32_state<3>({0, 7, 3}), test::u32_state<3>({0, 3, 7})}) {
        auto once = start;
        auto twice = start;
        if (!filling.apply(once, 2) || !filling.apply(twice, 1) || !filling.apply(twice, 1) || once != twice)
            return false;
    }

    return true;
}
static_assert(clamps_at_both_bounds());

bool conjunction_reconciles_as_one_operation() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<Game::State, Payload, 2>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {12, 34}, .authority = 0};
    constexpr auto application = bayou::game_application<crafting>();
    Replica player(epoch, 1, application);
    Replica root(epoch, 0, application);
    if (player.submit({2}, 0) != bayou::Result::Applied || player.view() != test::u32_state<3>({0, 1, 6}))
        return false;

    if (root.submit({1}, 0) != bayou::Result::Applied)
        return false;

    if (root.receive(*player.operation({.origin = 1, .sequence = 1}), 0) != bayou::Result::Applied ||
        player.receive(*root.operation({.origin = 0, .sequence = 1}), 0) != bayou::Result::Applied)
        return false;

    return root.view() == player.view() && player.view() == test::u32_state<3>({0, 0, 6}) &&
           player.retained_operations() == 2 && player.submit({2}, 0) == bayou::Result::Invalid;
}
} // namespace

int main() {
    return binds_runtime_initial_state(5) && replays_recorded_inputs() && rejects_unsafe_stable_effects() &&
                   conjunction_reconciles_as_one_operation()
               ? 0
               : 1;
}
