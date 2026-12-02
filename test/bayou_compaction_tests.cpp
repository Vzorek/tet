#include "bricks/tet/bayou/replica.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bayou = bricks::tet::bayou;
using bayou::Commit;
using bayou::OperationId;
using bayou::Result;

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": Bayou compaction check failed\n";
        std::abort();
    }
}

using State = std::uint32_t;
using Replica = bayou::Replica<State, char, 2, 4, 2, 2>;
constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {10, 20}, .authority = 0};
constexpr std::array targets{bayou::Lattice::Counter, bayou::Lattice::Flag};
constexpr auto timeout = bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 5};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 2};

void apply(State& state, const char&, const bayou::ExecutionContext&) {
    ++state;
}

void reconcile(State& state, const char&, const bayou::ExecutionContext&) {
    state += 100;
}

constexpr bayou::Application<State, char> app{.initial = {}, .check = nullptr, .apply = apply, .reconcile = reconcile};

bool forget(void*, const Replica::OperationType&) {
    return true;
}

bool pin(void*, const Replica::OperationType&) {
    return false;
}

void compact(Replica& replica, std::uint32_t frontier) {
    Replica::Compaction plan;
    require(replica.prepare_compaction(frontier, plan, forget) == Result::Applied);
    require(replica.apply_compaction(plan));
}

void repeated_cycles() {
    Replica replica(epoch, 0, app, targets, timeout);
    for (std::uint32_t i = 0; i < 12; ++i) {
        const auto now = 6 * i;
        OperationId id;
        require(replica.submit('a', now, increment, &id) == Result::Applied);
        require(id == (OperationId{.origin = 0, .sequence = i + 1}));
        const auto old = *replica.operation(id);
        Commit commit;
        require(replica.commit(now + 5, &commit) == Result::Applied);
        require(commit.position == i && commit.id == id);
        require(replica.committed_id(i) == id);
        Replica::Compaction plan;
        require(replica.prepare_compaction(i, plan, forget) == Result::Waiting);
        require(replica.prepare_compaction(i + 1, plan, pin) == Result::Waiting);
        require(replica.prepare_compaction(i + 1, plan) == Result::Waiting);
        compact(replica, i + 1);
        require(replica.retained_operations() == 0);
        require(replica.compacted_count() == i + 1);
        require(replica.progress().received[0] == i + 1);
        require(replica.progress().committed == i + 1);
        require(replica.publication_revision() == 1 + 2 * (i + 1));
        require(!replica.operation(id) && !replica.committed_id(i));
        require(replica.receive(old, now + 5) == Result::Obsolete);
        require(replica.receive(commit, now + 5) == Result::Obsolete);
        require(replica.stable_proof(id) == bayou::StableProof::Unknown);
        require(replica.stable_component(0, 0) == 2 * (i + 1));
        require(replica.stable_value(0) == 2 * (i + 1));
        require(replica.view() == i + 1);
    }
}

void tentative_survives_recovery() {
    Replica replica(epoch, 0, app, targets, timeout);
    require(replica.seal(5, 0) == Result::Applied);
    require(replica.submit('a', 0, increment) == Result::Applied);
    require(replica.receive(Replica::OperationType{.id = {.origin = 1, .sequence = 1},
                                                   .timestamp = 1,
                                                   .dependencies = {},
                                                   .payload = 'x',
                                                   .stable = increment},
                            2) == Result::Applied);
    require(replica.commit(5) == Result::Applied);
    require(replica.committed_view() == 1 && replica.view() == 101);
    Replica::Compaction plan;
    require(replica.prepare_compaction(1, plan, forget) == Result::Applied);
    std::vector<std::pair<Replica::RecordType, std::uint32_t>> suffix;
    require(replica.checkpoint_each_compacted(plan, [&](const auto& record, auto now) {
        suffix.emplace_back(record, now);
        return true;
    }));
    require(suffix.size() == 1 && suffix[0].second == 2);
    require(replica.apply_compaction(plan));
    Replica restored(epoch, 0, app, targets, timeout);
    require(restored.restore_compaction(plan));
    for (const auto& [record, now] : suffix)
        require(restored.restore(record, now) == Result::Applied);

    restored.finish_compaction_restore();
    require(restored.view() == replica.view());
    require(restored.committed_view() == replica.committed_view());
    require(restored.progress() == replica.progress());
    require(restored.publication_revision() == replica.publication_revision());
    require(restored.stable_value(0) == 4);
    require(restored.stable_component(0, 0) == 2 && restored.stable_component(0, 1) == 2);
    require(restored.latest_seal(0) == (bayou::Watermark{.origin = 0, .sequence = 0, .timestamp = 5}));
    require(restored.commit(4) == Result::Invalid);
    require(restored.commit(6) == Result::Waiting);
    Commit late;
    require(restored.commit(7, &late) == Result::Applied);
    require(late == (Commit{.position = 1, .id = {.origin = 1, .sequence = 1}}));
    require(restored.committed_view() == 101);
}

void evidence_pins_and_ambiguous_dependencies() {
    Replica replica(epoch, 0, app, targets, timeout);
    OperationId proof;
    require(replica.submit('a', 0, increment, &proof) == Result::Applied);
    require(replica.commit(5) == Result::Applied);
    const bayou::StableContribution depends{.authorization = bayou::Authorization::Stable,
                                            .target = 1,
                                            .value = 1,
                                            .threshold = bayou::no_target,
                                            .threshold_value = 0,
                                            .requires_id = proof};
    require(replica.submit('b', 5, depends) == Result::Applied);
    Replica::Compaction plan;
    require(replica.prepare_compaction(1, plan, forget) == Result::Waiting);
    require(replica.commit(10) == Result::Applied);
    compact(replica, 2);
    require(replica.stable_value(1) == 1);
    require(replica.submit('c', 10, depends) == Result::Waiting);
    Replica::OperationType remote{
        .id = {.origin = 1, .sequence = 1}, .timestamp = 2, .dependencies = {1, 0}, .payload = 'x', .stable = {}};
    require(replica.receive(remote, 10) == Result::Waiting);
    remote.dependencies[0] = 2;
    require(replica.receive(remote, 10) == Result::Invalid);
    remote.timestamp = 3;
    require(replica.receive(remote, 10) == Result::Applied);

    Replica unresolved(epoch, 0, app, targets, timeout);
    const bayou::StableContribution threshold{
        .authorization = bayou::Authorization::Stable, .target = 1, .value = 1, .threshold = 0, .threshold_value = 1};
    require(unresolved.submit('a', 0, threshold) == Result::Applied);
    require(unresolved.commit(5) == Result::Applied);
    require(unresolved.prepare_compaction(1, plan, forget) == Result::Waiting);
}

bool lookup(void* context, OperationId id, Replica::OperationType& operation) {
    const auto& archive = *static_cast<const std::vector<Replica::OperationType>*>(context);
    for (const auto& entry : archive) {
        if (entry.id != id)
            continue;

        operation = entry;
        return true;
    }

    return false;
}

void exact_archive_for_late_dependencies() {
    Replica replica(epoch, 0, app, targets, timeout);
    std::vector<Replica::OperationType> archive;
    for (std::uint32_t i = 0; i < 2; ++i) {
        OperationId id;
        require(replica.submit('a', i * 5, increment, &id) == Result::Applied);
        archive.push_back(*replica.operation(id));
        require(replica.commit((i + 1) * 5) == Result::Applied);
    }

    compact(replica, 2);
    replica.bind_archive_lookup(lookup, &archive);
    const bayou::StableContribution depends{.authorization = bayou::Authorization::Stable,
                                            .target = 1,
                                            .value = 1,
                                            .threshold = bayou::no_target,
                                            .threshold_value = 0,
                                            .requires_id = {.origin = 0, .sequence = 1}};
    const Replica::OperationType remote{
        .id = {.origin = 1, .sequence = 1}, .timestamp = 2, .dependencies = {1, 0}, .payload = 'x', .stable = depends};
    require(replica.receive(remote, 10) == Result::Applied);
    require(replica.stable_proof({.origin = 0, .sequence = 1}) == bayou::StableProof::Established);
    require(replica.stable_value(1) == 1);

    Replica restored(epoch, 0, app, targets, timeout);
    restored.bind_archive_lookup(lookup, &archive);
    require(restored.restore_compaction(replica.compaction()));
    require(replica.checkpoint_each(
        [&](const auto& record, auto now) { return restored.restore(record, now) == Result::Applied; }));
    restored.finish_compaction_restore();
    require(restored.stable_value(1) == 1 && restored.view() == replica.view());
}

struct ArchiveReadOnce {
    Replica::OperationType operation{};
    unsigned reads = 0;
    unsigned writes = 0;
};

bool lookup_once(void* context, OperationId id, Replica::OperationType& operation) {
    auto& archive = *static_cast<ArchiveReadOnce*>(context);
    if (++archive.reads > 1)
        throw std::runtime_error("archive unavailable");

    if (archive.operation.id != id)
        return false;

    operation = archive.operation;
    return true;
}

bayou::WriteResult count_write(void* context, const Replica::RecordType&, std::uint32_t) {
    ++static_cast<ArchiveReadOnce*>(context)->writes;
    return bayou::WriteResult::Accepted;
}

void archived_proof_is_resolved_before_persisting() {
    ArchiveReadOnce archive;
    Replica replica(epoch, 0, app, targets, timeout, count_write, &archive);
    OperationId id;
    require(replica.submit('a', 0, increment, &id) == Result::Applied);
    archive.operation = *replica.operation(id);
    require(replica.commit(5) == Result::Applied);
    compact(replica, 1);
    replica.bind_archive_lookup(lookup_once, &archive);

    const bayou::StableContribution depends{.authorization = bayou::Authorization::Stable,
                                            .target = 1,
                                            .value = 1,
                                            .threshold = bayou::no_target,
                                            .threshold_value = 0,
                                            .requires_id = id};
    const Replica::OperationType waiting{
        .id = {.origin = 1, .sequence = 2}, .timestamp = 3, .dependencies = {1, 1}, .payload = 'y', .stable = depends};
    require(replica.receive(waiting, 6) == Result::Applied);
    require(replica.stable_value(1) == 0 && archive.reads == 1 && archive.writes == 3);
    const Replica::OperationType predecessor{
        .id = {.origin = 1, .sequence = 1}, .timestamp = 2, .dependencies = {1, 0}, .payload = 'x', .stable = {}};
    require(replica.receive(predecessor, 7) == Result::Applied);
    require(replica.stable_value(1) == 1 && archive.reads == 1 && archive.writes == 4);
    require(replica.view() == 3 && replica.progress().received[1] == 2);
}

void reject_invalid_stable_snapshot_metadata() {
    Replica replica(epoch, 0, app, targets, timeout);
    require(replica.submit('a', 0, increment) == Result::Applied);
    require(replica.commit(5) == Result::Applied);
    compact(replica, 1);
    auto invalid_writer = replica.compaction();
    invalid_writer.stable_components[0][0] = 0;
    invalid_writer.stable_components[0][1] = 2;
    Replica restored(epoch, 0, app, targets, timeout);
    require(!restored.restore_compaction(invalid_writer));

    const std::array maximum_target{bayou::Lattice::Maximum};
    using MaximumReplica = bayou::Replica<State, char, 2, 4, 1, 2>;
    MaximumReplica maximum(epoch, 0, app, maximum_target, timeout);
    require(maximum.seal(1, 1) == Result::Applied);
    MaximumReplica::Compaction seal_only;
    require(maximum.prepare_compaction(0, seal_only) == Result::Applied);
    seal_only.stable_values[0] = 0;
    MaximumReplica restored_maximum(epoch, 0, app, maximum_target, timeout);
    require(!restored_maximum.restore_compaction(seal_only));

    require(maximum.submit('a', 1, {.authorization = bayou::Authorization::Unconditional, .target = 0, .value = 0}) ==
            Result::Applied);
    require(maximum.commit(6) == Result::Applied);
    require(maximum.prepare_compaction(1, seal_only, forget) == Result::Applied);
    require(restored_maximum.restore_compaction(seal_only));
    require(restored_maximum.stable_value(0) == 0);
}

void seal_capacity_and_stale_plan() {
    Replica replica(epoch, 0, app, targets, timeout);
    require(replica.seal(1, 1) == Result::Applied);
    require(replica.seal(2, 2) == Result::Applied);
    require(replica.seal(3, 2) == Result::Full);
    Replica::Compaction plan;
    require(replica.prepare_compaction(0, plan) == Result::Applied);
    require(replica.submit('a', 2) == Result::Applied);
    require(!replica.apply_compaction(plan));
    compact(replica, 0);
    require(replica.has_compaction() && replica.compacted_count() == 0);
    require(replica.receive(bayou::Watermark{.origin = 0, .sequence = 0, .timestamp = 1}, 2) == Result::Obsolete);
    require(replica.receive(bayou::Watermark{.origin = 0, .sequence = 0, .timestamp = 2}, 2) == Result::Duplicate);
    require(replica.receive(bayou::Watermark{.origin = 0, .sequence = 1, .timestamp = 2}, 2) == Result::Invalid);
    require(replica.seal(3, 2) == Result::Applied);
    require(replica.publication_revision() == 5);
}

void counter_limit_across_compactions() {
    constexpr auto max = std::numeric_limits<std::uint32_t>::max();
    Replica replica(epoch, 0, app, targets, timeout);
    require(replica.initialize(0, std::array<std::uint32_t, 2>{max - 8, 0}));
    for (std::uint32_t i = 0; i < 4; ++i) {
        require(replica.submit('a', i * 5, increment) == Result::Applied);
        require(replica.commit((i + 1) * 5) == Result::Applied);
        compact(replica, i + 1);
    }

    require(replica.stable_value(0) == max && replica.stable_component(0, 0) == 8);
    require(replica.submit('a', 20, increment) == Result::Full);
    Replica restored(epoch, 0, app, targets, timeout);
    require(restored.initialize(0, std::array<std::uint32_t, 2>{max - 8, 0}));
    require(restored.restore_compaction(replica.compaction()));
    require(restored.stable_value(0) == max);
}

} // namespace

int main() {
    repeated_cycles();
    tentative_survives_recovery();
    evidence_pins_and_ambiguous_dependencies();
    exact_archive_for_late_dependencies();
    archived_proof_is_resolved_before_persisting();
    reject_invalid_stable_snapshot_metadata();
    seal_capacity_and_stale_plan();
    counter_limit_across_compactions();
}
