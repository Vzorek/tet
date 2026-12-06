#include "bricks/tet/bayou/journal.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {

namespace bayou = bricks::tet::bayou;
using bricks::chronicler::Chronicler;
using Payload = std::array<std::uint8_t, 1>;
using Replica = bayou::Replica<std::uint32_t, Payload, 1, 8, 1>;
constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
constexpr bayou::Application<std::uint32_t, Payload> application{
    .initial = 0,
    .check = nullptr,
    .apply = [](std::uint32_t& state, const Payload& payload, const auto&) { state = state * 10 + payload.front(); },
};
constexpr bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 10};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr std::array targets{bayou::Lattice::Counter};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

void restore_checkpoint_and_suffix() {
    using Journal = bayou::NativeJournal<1, 1, 192>;
    esp_partition_t flash(6 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        require(journal.recover(replica), "empty log is ready");
        require(replica.submit({1}, 10, increment) == bayou::Result::Applied, "first operation is durable");
        require(journal.checkpoint(replica) == bayou::WriteResult::Accepted, "write complete recovery image");
        require(replica.submit({2}, 11, increment) == bayou::Result::Applied, "second operation is a journal suffix");
        require(replica.seal(8, 12) == bayou::Result::Applied, "seal is also in the suffix");
    }

    {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "reload finds Chronicler metadata");
        Journal journal(*log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        require(journal.recover(replica), "recover native image and suffix");
        require(journal.last_record_time() == 12, "recover the receipt-clock lower bound");
        require(replica.view() == 12 && replica.committed_view() == 0, "native replay reconstructs tentative state");
        require(replica.stable_value(0) == 2 && replica.progress().sealed[0] == 8,
                "recovery preserves permanent effects and watermarks");
        require(replica.commit(19) == bayou::Result::Waiting, "timeout still uses the original receipt time");
        require(replica.commit(20) == bayou::Result::Applied && replica.committed_view() == 1,
                "first timeout is exact");
        require(replica.commit(20) == bayou::Result::Waiting, "second receipt time is distinct");
        require(replica.commit(21) == bayou::Result::Applied && replica.committed_view() == 12,
                "second timeout is exact");
        require(journal.checkpoint(replica) == bayou::WriteResult::Accepted, "checkpoint retains commitment records");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "open second recovery");
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
    require(journal.recover(replica) && replica.committed_view() == 12 && replica.progress().committed == 2,
            "recovered checkpoint preserves the committed state");
    bayou::OperationId resumed;
    require(replica.submit({3}, 22, increment, &resumed) == bayou::Result::Applied && resumed.sequence == 3,
            "first submit after recovery advances its stable identity");
}

void image_limit_reserves_pending_commit() {
    // 56 bytes of records and reserve, plus the compaction fields the compact checkpoint would add.
    using Journal = bayou::NativeJournal<1, 1, 56 + bayou::NativeJournal<1, 1>::compaction_bytes(4, 1)>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
    require(journal.recover(replica), "empty bounded log is ready");
    require(replica.submit({1}, 0) == bayou::Result::Applied, "one operation fits with its commit reserve");
    const auto original = flash.bytes;
    require(replica.submit({2}, 1) == bayou::Result::Full, "second operation would exhaust the commit reserve");
    require(flash.bytes == original && replica.view() == 1 && replica.retained_operations() == 1,
            "refused operation does not mutate flash or the replica");
    require(replica.commit(10) == bayou::Result::Applied, "control record fits despite backpressure");
    require(journal.checkpoint(replica) == bayou::WriteResult::Accepted, "complete image still fits");
}

void invalid_native_recovery_fails_closed() {
    using Journal = bayou::NativeJournal<1, 1, 128>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    {
        bricks::tet::BayouJournal raw(log, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        raw.recover([](bool, const auto&) {});
        const std::array<std::uint8_t, 1> truncated{0};
        raw.append(truncated);
    }

    Journal journal(log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
    require(!journal.recover(replica), "malformed native records prevent recovery");
    require(replica.submit({1}, 0) == bayou::Result::JournalFault, "failed recovery cannot publish live writes");
}

void checkpoint_rejects_another_replica_with_the_same_epoch_and_image_size() {
    using Journal = bayou::NativeJournal<1, 1, 192>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica owner(epoch, 0, application, targets, policy, Journal::persist, &journal);
    Replica other(epoch, 0, application, targets, policy);
    require(journal.recover(owner), "bind the recovering replica to the journal");
    require(owner.submit({1}, 0) == bayou::Result::Applied && other.submit({2}, 0) == bayou::Result::Applied,
            "replicas have different same-size operations");
    const auto original = flash.bytes;
    require(journal.checkpoint(other) == bayou::WriteResult::Fault, "reject a checkpoint from an unrelated replica");
    require(flash.bytes == original, "unrelated replica cannot replace the durable recovery image");
    require(journal.checkpoint(owner) == bayou::WriteResult::Accepted, "the owner can still checkpoint");

    auto reopened = Chronicler::load(&flash, 1, false);
    require(reopened.has_value(), "reopen owner log");
    Journal replay(*reopened, epoch.epoch);
    Replica recovered(epoch, 0, application, targets, policy, Journal::persist, &replay);
    require(replay.recover(recovered) && recovered.view() == 1, "only the owner's state recovers");
}

void recovery_checks_binary_deployment_identity(bool checkpoint) {
    using Journal = bayou::NativeJournal<2, 1, 192>;
    using MemberReplica = bayou::Replica<std::uint32_t, Payload, 2, 8>;
    constexpr bayou::Epoch<2> roster{.epoch = 42, .members = {101, 102}, .authority = 0};
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, roster.epoch);
        MemberReplica owner(roster, 0, application, {}, policy, Journal::persist, &journal);
        require(journal.recover(owner) && owner.submit({3}, 0) == bayou::Result::Applied, "write scoped native record");
        if (checkpoint)
            require(journal.checkpoint(owner) == bayou::WriteResult::Accepted, "write scoped native image");
    }

    const auto try_recovery = [&](bayou::Epoch<2> configuration, bayou::Origin local, bool expected) {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "reopen scoped log");
        Journal journal(*log, configuration.epoch);
        MemberReplica replica(configuration, local, application, {}, policy, Journal::persist, &journal);
        require(journal.recover(replica) == expected,
                "recovery checks epoch, ordered members, authority and local origin");
        require(replica.view() == (expected ? 3u : 0u) && replica.retained_operations() == (expected ? 1u : 0u),
                "mismatched context is rejected before mutating replica state");
    };
    try_recovery({.epoch = 43, .members = {101, 102}, .authority = 0}, 0, false);
    try_recovery({.epoch = 42, .members = {102, 101}, .authority = 0}, 0, false);
    try_recovery({.epoch = 42, .members = {101, 103}, .authority = 0}, 0, false);
    try_recovery({.epoch = 42, .members = {101, 102}, .authority = 1}, 0, false);
    try_recovery(roster, 1, false);
    try_recovery(roster, 0, true);
}

void recovery_requires_a_pristine_replica() {
    using Journal = bayou::NativeJournal<1, 1, 192>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica existing(epoch, 0, application, targets, policy);
    require(existing.submit({1}, 0) == bayou::Result::Applied, "prepare unrelated live history");
    const auto original = flash.bytes;
    require(!journal.recover(existing), "recovery cannot attach to already live history");
    require(flash.bytes == original, "rejected recovery cannot change storage");
    Replica fresh(epoch, 0, application, targets, policy, Journal::persist, &journal);
    require(journal.recover(fresh), "early validation leaves the fresh-owner path usable");
}

} // namespace

int main() {
    restore_checkpoint_and_suffix();
    image_limit_reserves_pending_commit();
    invalid_native_recovery_fails_closed();
    checkpoint_rejects_another_replica_with_the_same_epoch_and_image_size();
    recovery_checks_binary_deployment_identity(false);
    recovery_checks_binary_deployment_identity(true);
    recovery_requires_a_pristine_replica();
}
