#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/game.hpp"
#include "support/u32_game.hpp"
#include "bricks/tet/bayou/replica.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>

namespace {

namespace bayou = bricks::tet::bayou;
namespace test = bricks::tet::test;
using State = bayou::Game<3>::State;

constexpr auto max_word = std::numeric_limits<std::uint32_t>::max();
constexpr bayou::ExecutionContext context{.id = {.origin = 1, .sequence = 1},
                                          .timestamp = 7,
                                          .late = false,
                                          .reason = bayou::Reason::None,
                                          .epoch = 42,
                                          .origin_identity = 102};
constexpr std::array captures{
    bayou::RandomCapture{.code = 12, .min = 0, .max = max_word, .count = 1},
    bayou::RandomCapture{.code = 22, .min = 10, .max = 20, .count = 3},
    bayou::RandomCapture{.code = 32, .min = 1, .max = 1, .count = 1},
};
constexpr std::array reordered_captures{captures[2], captures[1], captures[0]};
constexpr std::array actions{
    bayou::Action{.field = 0, .update = bayou::Update::Set, .value = 0, .capture = 12, .element = 0},
    bayou::Action{.field = 1, .update = bayou::Update::SubtractClamped, .value = 0, .capture = 22, .element = 1},
};
constexpr std::array overflow{
    bayou::Action{.field = 0, .update = bayou::Update::Set, .value = 9},
    bayou::Action{.field = 2, .update = bayou::Update::Add, .value = 0, .capture = 32, .element = 0},
};
constexpr std::array operations{
    bayou::OperationDef{.code = 10,
                        .predicates = {},
                        .apply = actions,
                        .reconcile = actions,
                        .stable = {},
                        .captures = captures,
                        .reject_on_submit = true},
    bayou::OperationDef{
        .code = 11, .predicates = {}, .apply = overflow, .reconcile = overflow, .stable = {}, .captures = captures},
};
constexpr std::array reordered{
    bayou::OperationDef{.code = 10,
                        .predicates = {},
                        .apply = actions,
                        .reconcile = actions,
                        .stable = {},
                        .captures = reordered_captures},
};
constexpr bayou::Game<3> game{
    .initial = test::u32_state<3>({0, 8, max_word}), .operations = operations, .layout = test::u32_layout<3>};
constexpr bayou::Game<3> reordered_game{.initial = {}, .operations = reordered, .layout = test::u32_layout<3>};

static_assert(game.valid());
static_assert(reordered_game.valid());
static_assert(game.capture(10, 12, 0, context) == 0xff3e2d3e);
static_assert(game.capture(11, 12, 0, context) == 0x888758f0);
static_assert(game.capture(10, 32, 0, context) == 1);
static_assert(bayou::detail::bounded_capture(0, 0, max_word) == 0);
static_assert(bayou::detail::bounded_capture(max_word, 0, max_word) == max_word);
static_assert(bayou::detail::bounded_capture(max_word, 3, 5) == 5);

constexpr std::array field_bounds{
    bayou::FieldBounds{.min = 0, .max = 100},
    bayou::FieldBounds{.min = 5, .max = 15},
    bayou::FieldBounds{},
};
constexpr std::array spend{
    bayou::Action{.field = 0, .update = bayou::Update::Subtract, .value = 10},
    bayou::Action{.field = 1, .update = bayou::Update::SubtractClamped, .value = 20},
};
constexpr std::array restore{
    bayou::Action{.field = 2, .update = bayou::Update::Set, .value = 1},
    bayou::Action{.field = 0, .update = bayou::Update::Add, .value = 10},
};
constexpr std::array require_reserve{bayou::Predicate{.field = 1, .comparison = bayou::Compare::Greater, .value = 5}};
constexpr std::array bounded_operations{
    bayou::OperationDef{.code = 10,
                        .predicates = require_reserve,
                        .apply = spend,
                        .reconcile = {},
                        .stable = {},
                        .captures = {},
                        .reject_on_submit = true},
    bayou::OperationDef{.code = 11,
                        .predicates = {},
                        .apply = restore,
                        .reconcile = restore,
                        .stable = {},
                        .captures = {},
                        .reject_on_submit = true},
};
constexpr bayou::Game<3> bounded_game{.initial = test::u32_state<3>({100, 10, 7}),
                                      .operations = bounded_operations,
                                      .bounds = field_bounds,
                                      .layout = test::u32_layout<3>};
static_assert(bounded_game.valid());
static_assert(!bayou::Game<3>{.initial = test::u32_state<3>({100, 4, 7}),
                              .operations = bounded_operations,
                              .bounds = field_bounds,
                              .layout = test::u32_layout<3>}
                   .valid());
static_assert(!bayou::Game<3>{.initial = test::u32_state<3>({100, 10, 7}),
                              .operations = bounded_operations,
                              .bounds = std::span{field_bounds}.first(2),
                              .layout = test::u32_layout<3>}
                   .valid());

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

void event_keys_and_lists() {
    auto replay = context;
    replay.id.origin = 0;
    replay.timestamp = 300;
    replay.late = true;
    replay.reason = bayou::Reason::Late;
    std::array<std::uint32_t, 3> output{};
    require(game.capture_list(10, 22, output, context) && output == decltype(output){10, 11, 14},
            "list values match the known vector");
    require(reordered_game.capture(10, 12, 0, replay) == game.capture(10, 12, 0, context),
            "epoch member identity identifies an origin across roster slots");
    require(reordered_game.capture(10, 22, 2, replay) == 14 && reordered_game.capture(10, 22, 0, replay) == 10,
            "descriptor and evaluation order, clock and replay reason leave draws unchanged");
    replay.id.sequence++;
    require(game.capture(10, 12, 0, replay) != game.capture(10, 12, 0, context), "sequence changes the draw");
    replay = context;
    replay.epoch++;
    require(game.capture(10, 12, 0, replay) != game.capture(10, 12, 0, context), "epoch changes the draw");
    replay = context;
    replay.origin_identity++;
    require(game.capture(10, 12, 0, replay) != game.capture(10, 12, 0, context), "origin identity changes the draw");
    require(!game.capture(10, 12, 1, context), "scalar capture only has an element at index zero");
    require(!game.capture(10, 12, 0, {}), "capture needs an event sequence");
    require(!game.capture_list(10, 12, output, context) && output == decltype(output){10, 11, 14},
            "mismatched list output stays unchanged");
}

void invalid_descriptors_are_rejected() {
    constexpr std::array bad_range{bayou::RandomCapture{.code = 12, .min = 5, .max = 4, .count = 1}};
    constexpr std::array duplicate{captures[0], captures[0]};
    constexpr std::array too_many_elements{bayou::RandomCapture{.code = 12, .min = 0, .max = 7, .count = 64},
                                           captures[1]};
    constexpr std::array<bayou::RandomCapture, 33> too_many_captures{};
    constexpr std::array missing_reference{
        bayou::Action{.field = 0, .update = bayou::Update::Set, .value = 0, .capture = 99, .element = 0}};
    constexpr std::array bad_index{
        bayou::Action{.field = 0, .update = bayou::Update::Set, .value = 0, .capture = 22, .element = 3}};
    const auto rejects = [](std::span<const bayou::RandomCapture> descriptors, std::span<const bayou::Action> apply) {
        const std::array definitions{bayou::OperationDef{
            .code = 10, .predicates = {}, .apply = apply, .reconcile = {}, .stable = {}, .captures = descriptors}};
        return !bayou::Game<3>{.initial = {}, .operations = definitions, .layout = test::u32_layout<3>}.valid();
    };
    require(rejects(bad_range, {}), "reversed bounds fail validation");
    require(rejects(duplicate, {}), "duplicate capture codes fail validation");
    require(rejects(too_many_elements, {}), "total list size is bounded");
    require(rejects(too_many_captures, {}), "capture table size is bounded");
    require(rejects(captures, missing_reference), "actions must use a declared capture code");
    require(rejects(captures, bad_index), "capture index must be within its declared count");

    const std::array definitions{bayou::OperationDef{
        .code = 10, .predicates = {}, .apply = {}, .reconcile = {}, .stable = {}, .captures = bad_range}};
    const bayou::Game<3> invalid_game{.initial = {}, .operations = definitions, .layout = test::u32_layout<3>};
    std::array<std::uint32_t, 1> output{17};
    require(!invalid_game.capture_list(10, 12, output, context) && output[0] == 17,
            "invalid descriptor leaves list output unchanged");
}

void captured_actions_are_atomic() {
    auto state = game.initial;
    require(!game.check(state, 10) && !game.apply(state, 10) && state == game.initial,
            "captured actions need an event identity");
    require(game.check(state, 10, context) && game.apply(state, 10, context) &&
                state == test::u32_state<3>({0xff3e2d3e, 0, max_word}),
            "captured operands drive updates including clamped subtraction");
    require(!game.check(state, 11, context) && !game.apply(state, 11, context) && !game.reconcile(state, 11, context) &&
                state == test::u32_state<3>({0xff3e2d3e, 0, max_word}),
            "overflow rolls back both apply and reconcile batches");
}

void replicas_use_the_origin_identity_during_replay() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<State, Payload, 2, 8, 1>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {101, 102}, .authority = 0};
    constexpr auto application = bayou::game_application<game>();
    constexpr std::array targets{bayou::Lattice::Counter};
    Replica authority(epoch, 0, application, targets, {.select = bayou::CommitPolicy::timeout_only, .timeout = 0});
    Replica follower(epoch, 1, application, targets);
    bayou::OperationId remote;
    require(authority.seal(5, 0) == bayou::Result::Applied, "authority advances its local clock");
    require(authority.submit({10}, 0) == bayou::Result::Applied && authority.commit(0) == bayou::Result::Applied,
            "authority commits a later-timestamp event");
    require(follower.submit({10}, 0, {}, &remote) == bayou::Result::Applied, "follower submits the early event");
    require(authority.receive(*follower.operation(remote), 1) == bayou::Result::Applied,
            "authority receives the early event and reconciles");
    require(follower.view() == test::u32_state<3>({0xff3e2d3e, 0, max_word}) && authority.view() == follower.view(),
            "tentative apply and late reconciliation use the same capture");
}

constexpr bayou::FieldValue scoped_draw(std::uint32_t owner) {
    if (owner == 102)
        return 0x9c4c1feb;

    if (owner == 103)
        return 0x0b5f43c7;

    return 0x35ec83b7;
}

void root_operations_have_owner_scoped_draws() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<State, Payload, 2>;
    using Codec = bayou::PacketCodec<2, 1>;
    auto application = bayou::game_application<game>();
    application.owner_scoped = true;
    application.admit = [](const State& state, const Payload& payload, const bayou::ExecutionContext& execution) {
        return game.capture(10, 12, 0, execution) == scoped_draw(game.value(state, 0)) &&
               game.admit(state, payload.front(), execution);
    };
    const Codec codec(42, application.resolve_stable);
    std::array<std::uint8_t, Codec::max_packet_bytes> first_packet{};
    std::optional<std::size_t> first_size;
    for (const auto owner : {102u, 103u, 0u}) {
        const bayou::Epoch<2> epoch{.epoch = 42, .members = {101, owner}, .authority = 0};
        application.initial = game.state({owner, 8, max_word});
        Replica root(epoch, 0, application);
        Replica follower(epoch, 1, application);
        Replica restored(epoch, 1, application);
        require(root.submit({10}, 0) == bayou::Result::Applied && game.value(root.view(), 0) == scoped_draw(owner),
                "root draw includes the stream owner during admission and apply");
        const auto operation = root.operation({.origin = 0, .sequence = 1});
        require(operation && follower.receive(*operation, 0) == bayou::Result::Applied &&
                    restored.restore(*operation, 0) == bayou::Result::Applied && follower.view() == root.view() &&
                    restored.view() == root.view(),
                "receipt and journal replay reconstruct the draw from the roster");
        std::array<std::uint8_t, Codec::max_packet_bytes> packet{};
        const auto size = codec.encode(*operation, packet);
        require(size.has_value(), "scoped draw needs no payload bytes");
        if (first_size) {
            require(size == first_size && packet == first_packet,
                    "identical root operations keep the same inner packet in each stream");
        } else {
            first_size = size;
            first_packet = packet;
        }
    }

    const bayou::Replica<State, Payload, 3> multi_owner({.epoch = 42, .members = {101, 102, 103}, .authority = 0}, 0,
                                                        application);
    require(!multi_owner.valid(), "owner scoping requires a singleton or root/owner roster");
}

void bounds_apply_atomically_and_failed_submissions_preserve_sequence() {
    auto state = bounded_game.initial;
    require(!bounded_game.check(state, 11) && !bounded_game.apply(state, 11) && !bounded_game.reconcile(state, 11) &&
                state == bounded_game.initial,
            "out-of-bounds results discard the whole update");
    require(bounded_game.apply(state, 10) && state == test::u32_state<3>({90, 5, 7}),
            "clamped subtraction stops at the field minimum");

    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<State, Payload, 1, 8, 1>;
    Replica replica({.epoch = 42, .members = {101}, .authority = 0}, 0, bayou::game_application<bounded_game>(),
                    {bayou::Lattice::Counter});
    bayou::OperationId accepted{};
    require(replica.submit({11}, 0, {}, &accepted) == bayou::Result::Invalid && accepted.sequence == 0 &&
                replica.view() == bounded_game.initial,
            "out-of-bounds submission preserves the view and accepted identity");
    require(replica.submit({10}, 0, {}, &accepted) == bayou::Result::Applied && accepted.sequence == 1 &&
                replica.view() == test::u32_state<3>({90, 5, 7}),
            "first accepted operation uses sequence one");
    require(replica.submit({10}, 0) == bayou::Result::Invalid, "failed predicate rejects a local submission");
    require(replica.submit({11}, 0, {}, &accepted) == bayou::Result::Applied && accepted.sequence == 2 &&
                replica.view() == test::u32_state<3>({100, 5, 1}),
            "next accepted operation follows the first without a sequence gap");
}

} // namespace

int main() {
    event_keys_and_lists();
    invalid_descriptors_are_rejected();
    captured_actions_are_atomic();
    replicas_use_the_origin_identity_during_replay();
    root_operations_have_owner_scoped_draws();
    bounds_apply_atomically_and_failed_submissions_preserve_sequence();
}
