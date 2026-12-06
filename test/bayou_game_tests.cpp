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

constexpr std::array prerequisites{
    bayou::Predicate{.field = 0, .comparison = bayou::Compare::GreaterEqual, .value = 2},
    bayou::Predicate{.field = 1, .comparison = bayou::Compare::Equal, .value = 0},
};
constexpr std::array reserve{
    bayou::Action{.field = 0, .update = bayou::Update::Subtract, .value = 2},
    bayou::Action{.field = 1, .update = bayou::Update::Add, .value = 1},
};
constexpr std::array refund{bayou::Action{.field = 2, .update = bayou::Update::Add, .value = 1}};
constexpr std::array overflow{
    bayou::Action{.field = 0, .update = bayou::Update::Set, .value = 7},
    bayou::Action{.field = 2, .update = bayou::Update::Add, .value = std::numeric_limits<bayou::FieldValue>::max()},
};
constexpr std::array underflow{
    bayou::Action{.field = 1, .update = bayou::Update::Set, .value = 8},
    bayou::Action{.field = 0, .update = bayou::Update::Subtract, .value = 4},
};
constexpr bayou::StableContribution badge{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr bayou::StableContribution gated_badge{
    .authorization = bayou::Authorization::Stable, .target = 0, .value = 1, .threshold = 0, .threshold_value = 2};
constexpr std::array operations{
    bayou::OperationDef{.code = 1, .predicates = prerequisites, .apply = reserve, .reconcile = refund, .stable = badge},
    bayou::OperationDef{.code = 2, .predicates = {}, .apply = overflow, .reconcile = overflow},
    bayou::OperationDef{.code = 3, .predicates = {}, .apply = underflow, .reconcile = {}},
    bayou::OperationDef{.code = 4, .predicates = {}, .apply = {}, .reconcile = {}, .stable = gated_badge},
};
constexpr bayou::Game<3> game{
    .initial = test::u32_state<3>({3, 0, 1}), .operations = operations, .layout = test::u32_layout<3>};
static_assert(game.valid());
static_assert(game.find(1)->stable == badge);
static_assert(game.find(0) == nullptr);
static_assert(game.find(5) == nullptr);

constexpr std::array invalid_fields{bayou::Action{.field = 3, .update = bayou::Update::Set, .value = 1}};
constexpr std::array invalid_operations{
    bayou::OperationDef{.code = 1, .predicates = {}, .apply = invalid_fields, .reconcile = {}}};
static_assert(!bayou::Game<3>{.initial = {}, .operations = invalid_operations, .layout = test::u32_layout<3>}.valid());
constexpr std::array mixed_guards{
    bayou::OperationDef{.code = 1, .predicates = {}, .apply = reserve, .reconcile = {}, .stable = gated_badge}};
static_assert(!bayou::Game<3>{.initial = {}, .operations = mixed_guards, .layout = test::u32_layout<3>}.valid());

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

void game_rules_apply_and_reconcile() {
    auto state = game.initial;
    require(game.check(state, 1), "both application conditions initially hold");
    require(game.apply(state, 1) && state == test::u32_state<3>({1, 1, 1}),
            "the accepted operation updates its fields");
    require(!game.check(state, 1), "conditions are checked against the replay state");
    require(game.reconcile(state, 1) && state == test::u32_state<3>({1, 1, 2}), "reconciliation runs its own actions");
    require(game.find(1)->stable == badge, "permanent contribution is independent of the application check");
}

void failed_actions_are_atomic() {
    auto state = game.initial;
    require(!game.check(state, 2), "overflow is a dependency-check failure");
    require(!game.apply(state, 2) && state == game.initial, "overflow discards the whole apply batch");
    require(!game.reconcile(state, 2) && state == game.initial, "overflow discards the whole reconcile batch");
    require(!game.check(state, 3) && !game.apply(state, 3) && state == game.initial,
            "underflow discards the whole batch");
    require(!game.check(state, 5) && !game.apply(state, 5) && !game.reconcile(state, 5) && state == game.initial,
            "unknown operation codes leave state unchanged");
}

void native_replica_runs_generated_rules() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<bayou::Game<3>::State, Payload, 2, 8, 1>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {101, 102}, .authority = 0};
    constexpr auto application = bayou::game_application<game>();
    constexpr std::array targets{bayou::Lattice::Counter};
    Replica authority(epoch, 0, application, targets, {.select = bayou::CommitPolicy::timeout_only, .timeout = 0});
    Replica follower(epoch, 1, application, targets);
    bayou::OperationId first;
    bayou::OperationId late;
    bayou::Commit first_commit;
    bayou::Commit late_commit;

    require(authority.seal(5, 0) == bayou::Result::Applied, "authority advances its local clock");
    require(authority.submit({1}, 0, {}, &first) == bayou::Result::Applied,
            "authority attaches the generated contribution");
    require(authority.commit(0, &first_commit) == bayou::Result::Applied, "authority commits its operation");
    require(follower.submit({1}, 0, {}, &late) == bayou::Result::Applied, "offline follower accepts its own operation");
    auto tampered = *follower.operation(late);
    tampered.stable.value = 2;
    require(authority.receive(tampered, 1) == bayou::Result::Invalid,
            "wire effect must match the generated operation code");
    require(authority.receive(*follower.operation(late), 1) == bayou::Result::Applied,
            "authority receives the late operation");
    require(authority.view() == test::u32_state<3>({1, 1, 2}), "late replay runs generated reconciliation");
    require(authority.commit(1, &late_commit) == bayou::Result::Applied, "authority commits late reconciliation");

    require(follower.receive(*authority.operation(first), 1) == bayou::Result::Applied,
            "follower learns the authority operation");
    require(follower.receive(first_commit, 1) == bayou::Result::Applied, "follower applies initial commitment");
    require(follower.receive(late_commit, 1) == bayou::Result::Applied, "follower applies late commitment");
    require(follower.view() == authority.view() && follower.committed_view() == authority.committed_view(),
            "replicas converge on the generated state");
    require(follower.stable_value(0) == 2 && authority.stable_value(0) == 2,
            "permanent contributions survive late reconciliation");
}

void failed_reconciliation_rejects_only_the_effect() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<bayou::Game<3>::State, Payload, 1, 4, 1>;
    constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
    constexpr auto application = bayou::game_application<game>();
    std::uint32_t persisted = 0;
    Replica replica(
        epoch, 0, application, {bayou::Lattice::Counter}, {},
        [](void* context, const Replica::RecordType&, std::uint32_t) {
            ++*static_cast<std::uint32_t*>(context);
            return bayou::WriteResult::Accepted;
        },
        &persisted);
    require(replica.submit({99}, 0) == bayou::Result::Invalid, "unknown generated code is rejected at admission");
    require(replica.submit({2}, 0) == bayou::Result::Applied,
            "overflowing fallback does not reject the history record");
    require(replica.view() == game.initial && replica.retained_operations() == 1 && persisted == 1,
            "overflow rejects all fallback actions while the journal retains the operation");
}

constexpr std::array stock_guard{bayou::Predicate{.field = 0, .comparison = bayou::Compare::GreaterEqual, .value = 1}};
constexpr std::array spend_batch{bayou::Action{.field = 0, .update = bayou::Update::Subtract, .value = 1}};
constexpr std::array spend_fallback{
    bayou::Action{.field = 1, .update = bayou::Update::Add, .value = 1},
    bayou::Action{.field = 0, .update = bayou::Update::Subtract, .value = 1},
};
constexpr std::array stock_operations{
    bayou::OperationDef{.code = 1, .predicates = stock_guard, .apply = spend_batch, .reconcile = spend_fallback}};
constexpr bayou::Game<2> stock_game{
    .initial = test::u32_state<2>({1, 0}), .operations = stock_operations, .layout = test::u32_layout<2>};

void partitioned_reconciliation_allows_history_to_converge() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<bayou::Game<2>::State, Payload, 2, 4>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {101, 102}, .authority = 0};
    constexpr auto application = bayou::game_application<stock_game>();
    Replica authority(epoch, 0, application, {}, {.select = bayou::CommitPolicy::timeout_only, .timeout = 0});
    Replica follower(epoch, 1, application);
    bayou::OperationId first, second;
    require(authority.submit({1}, 0, {}, &first) == bayou::Result::Applied,
            "authority spends available stock in partition");
    require(follower.submit({1}, 0, {}, &second) == bayou::Result::Applied,
            "follower spends available stock in partition");
    require(authority.receive(*follower.operation(second), 1) == bayou::Result::Applied,
            "authority retains conflicting spend");
    require(follower.receive(*authority.operation(first), 1) == bayou::Result::Applied,
            "follower retains prior spend and replays its own");
    require(authority.view() == test::u32_state<2>({0, 0}) && follower.view() == authority.view(),
            "failed fallback leaves every field unchanged on both replicas");
    for (const auto id : {first, second}) {
        bayou::Commit commit;
        require(authority.commit(1, &commit) == bayou::Result::Applied && commit.id == id,
                "authority commits both history records");
        require(follower.receive(commit, 1) == bayou::Result::Applied, "follower follows the complete prefix");
    }

    require(authority.progress().committed == 2 && follower.committed_view() == authority.committed_view(),
            "both replicas converge on the committed outcome");
}

void stable_threshold_waits_for_permanent_contributions() {
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<bayou::Game<3>::State, Payload, 1, 4, 1>;
    constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
    Replica replica(epoch, 0, bayou::game_application<game>(), {bayou::Lattice::Counter});
    bayou::OperationId guarded;
    require(replica.submit({4}, 0, {}, &guarded) == bayou::Result::Applied, "the guarded operation is retained");
    require(!replica.stable_has(guarded) && replica.stable_value(0) == 0, "the permanent threshold starts pending");
    require(replica.submit({1}, 0) == bayou::Result::Applied, "first permanent contribution is accepted");
    require(!replica.stable_has(guarded) && replica.stable_value(0) == 1, "one contribution leaves the guard pending");
    require(replica.submit({1}, 0) == bayou::Result::Applied, "second permanent contribution is accepted");
    require(replica.stable_has(guarded) && replica.stable_value(0) == 3,
            "the threshold activates the guarded contribution");
}

} // namespace

int main() {
    game_rules_apply_and_reconcile();
    failed_actions_are_atomic();
    native_replica_runs_generated_rules();
    failed_reconciliation_rejects_only_the_effect();
    partitioned_reconciliation_allows_history_to_converge();
    stable_threshold_waits_for_permanent_contributions();
}
