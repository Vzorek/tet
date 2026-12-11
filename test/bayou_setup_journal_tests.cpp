#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/game/setup.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include <span>

namespace {

namespace bayou = bricks::tet::bayou;
using bricks::chronicler::Chronicler;
using State = std::array<std::uint32_t, 2>;
using Payload = std::array<std::uint8_t, 1>;
using Replica = bayou::Replica<State, Payload, 1, 8, 2>;
using Journal = bayou::NativeJournal<1, 1, 192, 16>;
constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
constexpr bayou::Application<State, Payload> application{
    .initial = {0, 0},
    .check = nullptr,
    .apply = [](State& state, const Payload& payload, const auto&) { state[1] += state[0] * payload.front(); },
};
constexpr auto bootstrap = [] {
    auto app = application;
    app.requires_initialization = true;
    return app;
}();
constexpr std::array targets{bayou::Lattice::Counter, bayou::Lattice::Flag};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
constexpr std::array fields{
    bayou::SetupField{
        .code = 1, .bounds = {.min = 1, .max = 50}, .initializer = {.kind = bayou::InitKind::Bundle, .first = 20}},
    bayou::SetupField{.code = 2,
                      .bounds = {.min = 0, .max = 20},
                      .initializer = {.kind = bayou::InitKind::Random, .first = 0, .last = 20}},
    bayou::SetupField{
        .code = 3, .bounds = {.min = 0, .max = 10}, .initializer = {.kind = bayou::InitKind::Bundle, .first = 30}},
    bayou::SetupField{
        .code = 4, .bounds = {.min = 0, .max = 1}, .initializer = {.kind = bayou::InitKind::Literal, .first = 1}},
};
constexpr std::array row{bayou::SetupEntry{.key = 20, .value = 4}, bayou::SetupEntry{.key = 30, .value = 7}};
constexpr bayou::SetupContext setup{.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 21, .row = row};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

constexpr bayou::Placement word(std::size_t i) {
    return {.offset = static_cast<std::uint16_t>(4 * i), .width = 4};
}

/// The fields' setup values, each in 4 bytes.
bool resolve(const bayou::SetupContext& context, std::span<std::uint8_t, 16> bytes) {
    std::array<std::uint32_t, 4> words{};
    if (!bayou::resolve_setup(fields, context, words))
        return false;

    for (std::size_t i = 0; i < words.size(); ++i)
        bayou::store_value(bytes, word(i), words[i]);

    return true;
}

bool install(Replica& replica, std::span<const std::uint8_t, 16> bytes) {
    std::array<std::uint32_t, 4> words{};
    for (std::size_t i = 0; i < words.size(); ++i)
        words[i] = static_cast<std::uint32_t>(bayou::load_value(bytes, word(i)));

    if (words[0] < fields[0].bounds.min || words[0] > fields[0].bounds.max || words[1] > fields[1].bounds.max)
        return false;

    return replica.initialize({words[0], words[1]}, std::span(words).last<2>());
}

void baseline_survives_without_operations_and_with_a_checkpoint() {
    esp_partition_t flash(6 * 4096);
    State baseline;
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        require(journal.recover(
                    replica, [](auto bytes) { return resolve(setup, bytes); }, install),
                "resolve and persist setup before accepting operations");
        baseline = replica.view();
        require(baseline[0] == 4 && replica.committed_view() == baseline && replica.stable_value(0) == 7 &&
                    replica.stable_value(1) == 1 && journal.image_bytes() > 0,
                "the resolved info, state and target values form the recovery image");
    }

    {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "reopen baseline-only journal");
        Journal journal(*log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        bool resolved = false;
        const bayou::SetupContext missing_row{.mac = setup.mac, .session_seed = setup.session_seed + 1};
        const auto original = flash.bytes;
        require(journal.recover(
                    replica,
                    [&](auto bytes) {
                        resolved = true;
                        return resolve(missing_row, bytes);
                    },
                    install) &&
                    !resolved && flash.bytes == original,
                "reopen saved baseline without evaluating the changed seed and missing bundle");
        require(replica.view() == baseline && replica.stable_value(0) == 7 && replica.stable_value(1) == 1,
                "restore saved baseline before the first operation");
        require(replica.submit({2}, 10, increment) == bayou::Result::Applied &&
                    replica.commit(10) == bayou::Result::Applied,
                "apply and commit an operation from restored setup");
        require(journal.checkpoint(replica) == bayou::WriteResult::Accepted,
                "checkpoint contains the original baseline and the admitted records");
        require(replica.submit({3}, 11, increment) == bayou::Result::Applied, "append an operation to the checkpoint");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "reopen checkpoint and suffix");
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 0, bootstrap, targets, policy, Journal::persist, &journal);
    require(journal.recover(replica, [](auto) { return false; }, install), "reuse saved setup after checkpoint");
    require(replica.committed_view() == State{4, baseline[1] + 8} && replica.view() == State{4, baseline[1] + 20} &&
                replica.stable_value(0) == 9 && replica.stable_value(1) == 1 && journal.last_record_time() == 11,
            "restore setup before replaying committed and tentative operations exactly once");
    require(replica.stable_component(0, 0) == 2 && replica.stable_component(1, 0) == 0 &&
                !replica.stable_component(0, 2),
            "environment publication restores only this writer's contributions, excluding shared setup");
}

void rejected_setup_does_not_write_a_baseline() {
    for (const auto invalid : {State{0, 2}, State{4, 2}}) {
        esp_partition_t flash(4 * 4096);
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        const auto original = flash.bytes;
        require(!journal.recover(
                    replica,
                    [&](auto bytes) {
                        const std::array values{invalid[0], 0u, 7u, invalid[1]};
                        for (std::size_t i = 0; i < values.size(); ++i)
                            bayou::store_value(bytes, word(i), values[i]);
                        return true;
                    },
                    install),
                "reject invalid generated state or flag value");
        require(flash.bytes == original && replica.view() == application.initial && replica.stable_value(0) == 0,
                "invalid setup changes neither flash nor replica state");
        require(replica.submit({1}, 0, increment) == bayou::Result::JournalFault,
                "failed setup does not bind a live writer");
    }
}

void failed_baseline_write_can_be_retried_after_reload() {
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        flash.writes_until_failure = 1;
        require(!journal.recover(
                    replica, [](auto bytes) { return resolve(setup, bytes); }, install),
                "a torn baseline write does not bind the replica");
        require(replica.submit({1}, 0, increment) == bayou::Result::JournalFault,
                "no operations are admitted after a torn baseline write");
    }

    flash.writes_until_failure = -1;
    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "reopen journal after torn baseline");
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
    bool resolved = false;
    require(journal.recover(
                replica,
                [&](auto bytes) {
                    resolved = true;
                    return resolve(setup, bytes);
                },
                install) &&
                resolved,
            "a missing committed baseline can be resolved again");
    require(replica.submit({1}, 0, increment) == bayou::Result::Applied, "recovered journal admits operations");
}

void counter_baseline_reserves_headroom_for_admitted_increments() {
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
    constexpr auto initial = std::numeric_limits<std::uint32_t>::max() - 8;
    require(journal.recover(
                replica,
                [](auto bytes) {
                    const std::array values{4u, 2u, initial, 0u};
                    for (std::size_t i = 0; i < values.size(); ++i)
                        bayou::store_value(bytes, word(i), values[i]);
                    return true;
                },
                install),
            "install a high counter baseline");
    require(!replica.initialize({1, 1}, std::array{0u, 0u}), "the baseline cannot be initialized a second time");
    auto too_large = increment;
    too_large.value = 2;
    const auto original = flash.bytes;
    require(replica.submit({1}, 0, too_large) == bayou::Result::Invalid && flash.bytes == original,
            "oversized increment cannot reduce the headroom guaranteed for all retained operations");
    require(replica.submit({1}, 0, increment) == bayou::Result::Applied && replica.stable_value(0) == initial + 1,
            "a bounded increment grows the counter from the saved initial value");
}

void setup_uses_the_same_checkpoint_budget_as_operations() {
    using BoundedJournal = bayou::NativeJournal<1, 1, 56, 16>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    BoundedJournal journal(log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, BoundedJournal::persist, &journal);
    require(journal.recover(
                replica, [](auto bytes) { return resolve(setup, bytes); }, install),
            "bounded journal can preserve its baseline");
    const auto original = flash.bytes;
    require(replica.submit({1}, 0, increment) == bayou::Result::Full && replica.retained_operations() == 0 &&
                flash.bytes == original,
            "reject operations whose commit reserve would displace setup from a checkpoint");
    require(journal.checkpoint(replica) == bayou::WriteResult::Accepted, "the baseline remains checkpointable");
}

void bootstrap_requires_setup_before_reading_or_writing_state() {
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica replica(epoch, 0, bootstrap, targets, policy, Journal::persist, &journal);
    require(replica.valid() && replica.pristine() && !replica.ready(), "bootstrap accepts setup before ingress");
    const auto rejects_read = [](auto&& read) {
        try {
            read();
        } catch (const std::logic_error&) {
            return true;
        }

        return false;
    };
    require(rejects_read([&] { (void)replica.view(); }) && rejects_read([&] { (void)replica.committed_view(); }) &&
                rejects_read([&] { (void)replica.stable_value(0); }),
            "state and stable targets are unavailable before setup");
    const auto original = flash.bytes;
    const Replica::OperationType operation{
        .id = {.origin = 0, .sequence = 1}, .timestamp = 1, .dependencies = {}, .payload = {1}};
    require(replica.submit({1}, 0, increment) == bayou::Result::Invalid &&
                replica.receive(bayou::Watermark{.origin = 0, .sequence = 0, .timestamp = 1}, 0) ==
                    bayou::Result::Invalid &&
                replica.restore(operation, 0) == bayou::Result::Invalid &&
                !replica.checkpoint_each([](const auto&, auto) { return true; }) && flash.bytes == original,
            "bootstrap rejects all ingress and replay without mutating flash");
    require(journal.recover(
                replica, [](auto bytes) { return resolve(setup, bytes); }, install) &&
                replica.ready() && replica.view()[0] == 4 && replica.stable_value(0) == 7 &&
                replica.submit({1}, 0, increment) == bayou::Result::Applied,
            "durable setup makes state available and enables live ingress");
}

} // namespace

int main() {
    baseline_survives_without_operations_and_with_a_checkpoint();
    rejected_setup_does_not_write_a_baseline();
    failed_baseline_write_can_be_retried_after_reload();
    counter_baseline_reserves_headroom_for_admitted_increments();
    setup_uses_the_same_checkpoint_budget_as_operations();
    bootstrap_requires_setup_before_reading_or_writing_state();
}
