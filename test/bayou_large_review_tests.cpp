#include "bricks/tet/bayou/random.hpp"
#include "bricks/tet/bayou/replica.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <random>
#include <source_location>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace bayou = bricks::tet::bayou;

namespace {

using Replica = bayou::Replica<std::uint32_t, std::uint32_t, 4, 128, 3>;
using Operation = Replica::OperationType;
using Record = Replica::RecordType;
using bayou::Result;

constexpr bayou::Epoch<4> epoch{.epoch = 42, .members = {10, 20, 30, 40}, .authority = 0};
constexpr std::array targets{bayou::Lattice::Counter, bayou::Lattice::Maximum, bayou::Lattice::Flag};
constexpr bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

bool check(const std::uint32_t& state, const std::uint32_t& payload, const bayou::ExecutionContext&) {
    return (state ^ payload) % 4 != 0;
}

void update(std::uint32_t& state, const std::uint32_t& payload, const bayou::ExecutionContext& context) {
    state = state * 16777619u ^ bayou::detail::capture_word(context, payload, 0, 0);
    state ^= static_cast<std::uint32_t>(context.reason) * 2654435761u;
    state += context.timestamp;
}

constexpr bayou::Application<std::uint32_t, std::uint32_t> app{
    .initial = 17, .check = check, .apply = update, .reconcile = update};

struct Trace {
    std::uint32_t seed;
    unsigned round = 0;
    std::vector<std::pair<bayou::OperationId, std::uint32_t>> attempts;

    void require(bool ok, std::string_view message,
                 std::source_location where = std::source_location::current()) const {
        if (ok)
            return;

        std::cerr << where.file_name() << ':' << where.line() << ' ' << message << " seed=" << seed
                  << " round=" << round << '\n';
        for (const auto& [id, code] : attempts)
            std::cerr << unsigned{id.origin} << ':' << id.sequence << '/' << code << ' ';

        std::cerr << '\n';
        std::abort();
    }
};

struct History {
    std::vector<Operation> operations;
    std::array<std::uint32_t, 4> latest{};
    std::array<std::uint32_t, 4> seal_time{};
    std::array<std::array<std::uint32_t, 4>, 3> components{};
    std::uint32_t committed = app.initial;
    std::tuple<std::uint32_t, bayou::Origin, std::uint32_t> greatest{};
    unsigned late = 0;

    static bool lookup(void* context, bayou::OperationId id, Operation& found) {
        const auto& operations = static_cast<History*>(context)->operations;
        const auto item =
            std::find_if(operations.begin(), operations.end(), [id](const Operation& op) { return op.id == id; });
        if (item == operations.end())
            return false;

        found = *item;
        return true;
    }

    Operation next(std::mt19937& random) {
        Operation op;
        const auto origin = static_cast<bayou::Origin>(1 + random() % 2);
        const auto other = static_cast<bayou::Origin>(3 - origin);
        op.id = {.origin = origin, .sequence = latest[origin] + 1};
        op.dependencies[origin] = latest[origin]++;
        if (random() % 2 == 0)
            op.dependencies[other] = latest[other];

        for (const auto& prior : operations) {
            if (prior.id.sequence <= op.dependencies[prior.id.origin])
                op.timestamp = std::max(op.timestamp, prior.timestamp);
        }

        op.timestamp = std::max(op.timestamp, seal_time[origin]);
        op.timestamp += 1 + random() % 3;
        op.payload = random();
        op.stable = {.authorization = bayou::Authorization::Unconditional,
                     .target = static_cast<bayou::Target>(random() % 3),
                     .value = 1};
        if (op.stable.target != 2)
            op.stable.value = 1 + random() % 50;

        if (op.dependencies[origin] && random() % 3 == 0) {
            op.stable.authorization = bayou::Authorization::Stable;
            op.stable.requires_id = {.origin = origin, .sequence = op.dependencies[origin]};
        }

        auto& component = components[op.stable.target][origin];
        if (op.stable.target == 0)
            component += op.stable.value;
        else
            component = std::max(component, op.stable.value);

        operations.push_back(op);
        return op;
    }

    void commit(const Trace& trace, bayou::OperationId id) {
        Operation op;
        trace.require(lookup(this, id, op), "missing oracle operation");
        const auto key = std::tuple{op.timestamp, id.origin, id.sequence};
        const bool is_late = key < greatest;
        late += is_late;
        bayou::ExecutionContext context{.id = id,
                                        .timestamp = op.timestamp,
                                        .late = is_late,
                                        .reason = bayou::Reason::None,
                                        .epoch = epoch.epoch,
                                        .origin_identity = epoch.members[id.origin],
                                        .owner_identity = 0};
        if (is_late)
            context.reason = bayou::Reason::Late;
        else if (!check(committed, op.payload, context))
            context.reason = bayou::Reason::DependencyCheck;

        update(committed, op.payload, context);
        greatest = std::max(greatest, key);
    }
};

bool forget(void*, const Operation&) {
    return true;
}

std::unique_ptr<Replica> create(bayou::Origin local, History& history) {
    auto replica = std::make_unique<Replica>(epoch, local, app, targets, policy);
    replica->bind_archive_lookup(History::lookup, &history);
    return replica;
}

void compare(const Trace& trace, const Replica& left, const Replica& right) {
    trace.require(left.progress() == right.progress(), "progress differs");
    trace.require(left.view() == right.view(), "tentative view differs");
    trace.require(left.committed_view() == right.committed_view(), "committed view differs");
    trace.require(left.publication_revision() == right.publication_revision(), "revision differs");
    for (bayou::Target target = 0; target < targets.size(); ++target) {
        trace.require(left.stable_value(target) == right.stable_value(target), "stable value differs");
        for (bayou::Origin writer = 0; writer < epoch.members.size(); ++writer)
            trace.require(left.stable_component(target, writer) == right.stable_component(target, writer),
                          "writer component differs");
    }
}

void compact_and_restart(const Trace& trace, History& history, std::unique_ptr<Replica>& replica) {
    Replica::Compaction plan;
    const auto result = replica->prepare_compaction(replica->progress().committed, plan, forget);
    if (result == Result::Waiting)
        return;

    trace.require(result == Result::Applied, "could not prepare compaction");
    auto restored = create(3, history);
    trace.require(restored->restore_compaction(plan), "could not restore prepared base");
    trace.require(
        replica->checkpoint_each_compacted(
            plan, [&](const auto& record, auto now) { return restored->restore(record, now) == Result::Applied; }),
        "could not restore suffix");
    restored->finish_compaction_restore();
    compare(trace, *replica, *restored);
    trace.require(replica->apply_compaction(plan), "could not apply prepared base");
    compare(trace, *replica, *restored);
    replica = std::move(restored);
}

Result deliver(Replica& replica, const Record& record, std::uint32_t now) {
    return std::visit([&](const auto& value) { return replica.receive(value, now); }, record);
}

bayou::OperationId identity(const Record& record) {
    if (const auto* op = std::get_if<Operation>(&record))
        return op->id;

    if (const auto* commit = std::get_if<bayou::Commit>(&record))
        return commit->id;

    const auto& seal = std::get<bayou::Watermark>(record);
    return {.origin = seal.origin, .sequence = seal.sequence};
}

void shuffled_delivery(Trace& trace, History& history, std::unique_ptr<Replica>& replica, std::vector<Record> packets,
                       std::mt19937& random, bool compact, std::uint32_t& now) {
    std::shuffle(packets.begin(), packets.end(), random);
    while (!packets.empty()) {
        std::vector<Record> waiting;
        for (const auto& packet : packets) {
            const auto outcome = deliver(*replica, packet, ++now);
            trace.attempts.emplace_back(identity(packet), 100 * packet.index() + static_cast<unsigned>(outcome));
            if (outcome == Result::Waiting)
                waiting.push_back(packet);
            else
                trace.require(outcome == Result::Applied || outcome == Result::Duplicate || outcome == Result::Obsolete,
                              "rejected valid record");

            if (compact && random() % 4 == 0)
                compact_and_restart(trace, history, replica);
        }

        trace.require(waiting.size() < packets.size(), "retries made no progress");
        packets = std::move(waiting);
    }
}

unsigned exercise(std::uint32_t seed) {
    Trace trace{.seed = seed, .round = 0, .attempts = {}};
    std::mt19937 random(seed);
    History history;
    auto authority = create(0, history);
    auto reference = create(3, history);
    auto compacted = create(3, history);
    std::uint32_t root_now = 0, reference_now = 0, compacted_now = 0;
    for (; trace.round < 12; ++trace.round) {
        trace.attempts.clear();
        std::array<Operation, 5> writes{};
        std::vector<Record> packets;
        for (auto& op : writes) {
            op = history.next(random);
            packets.emplace_back(op);
            if (random() % 2 == 0)
                packets.emplace_back(op);
        }

        std::shuffle(writes.begin(), writes.end(), random);
        for (const auto& op : writes) {
            trace.require(authority->receive(op, ++root_now) == Result::Applied, "authority rejected valid operation");
            bayou::Commit commit;
            while (authority->commit(root_now, &commit) == Result::Applied) {
                history.commit(trace, commit.id);
                packets.emplace_back(commit);
                if (random() % 2 == 0)
                    packets.emplace_back(commit);
            }
        }

        for (bayou::Origin origin = 1; origin <= 2; ++origin) {
            if (random() % 2 == 0)
                continue;

            auto& time = history.seal_time[origin];
            ++time;
            Operation latest;
            if (History::lookup(&history, {.origin = origin, .sequence = history.latest[origin]}, latest))
                time = std::max(time, latest.timestamp);

            const bayou::Watermark seal{.origin = origin, .sequence = history.latest[origin], .timestamp = time};
            trace.require(authority->receive(seal, ++root_now) == Result::Applied, "authority rejected valid seal");
            packets.emplace_back(seal);
            if (random() % 2 == 0)
                packets.emplace_back(seal);
        }

        shuffled_delivery(trace, history, reference, packets, random, false, reference_now);
        trace.attempts.clear();
        shuffled_delivery(trace, history, compacted, packets, random, true, compacted_now);
        compare(trace, *authority, *reference);
        compare(trace, *reference, *compacted);
        trace.require(compacted->progress().committed == history.operations.size(),
                      "authority did not drain ready work");
        trace.require(authority->committed_view() == history.committed, "oracle committed state differs");
        for (const auto& op : writes)
            trace.require(compacted->stable_proof(op.id) == bayou::StableProof::Established, "stable proof lost");

        for (bayou::Target target = 0; target < targets.size(); ++target) {
            std::uint32_t merged = 0;
            for (bayou::Origin writer = 0; writer < epoch.members.size(); ++writer) {
                const auto expected = history.components[target][writer];
                trace.require(compacted->stable_component(target, writer) == expected,
                              "oracle writer component differs");
                if (targets[target] == bayou::Lattice::Counter)
                    merged += expected;
                else
                    merged = std::max(merged, expected);
            }

            const auto stable =
                targets[target] == bayou::Lattice::Maximum && merged == 0 ? std::nullopt : std::optional{merged};
            trace.require(compacted->stable_value(target) == stable, "oracle stable value differs");
        }

        compact_and_restart(trace, history, compacted);
        trace.require(compacted->retained_operations() == 0, "could not reclaim fully committed window");
    }

    return history.late;
}

void reject_impossible_records() {
    Trace trace{.seed = 0, .round = 0, .attempts = {}};
    History history;
    auto replica = create(3, history);
    const Operation first{
        .id = {.origin = 1, .sequence = 1}, .timestamp = 4, .dependencies = {}, .payload = 0, .stable = {}};
    const Operation third_too_early{
        .id = {.origin = 1, .sequence = 3}, .timestamp = 5, .dependencies = {0, 2, 0, 0}, .payload = 0, .stable = {}};
    const Operation impossible_hole{
        .id = {.origin = 1, .sequence = 2}, .timestamp = 1, .dependencies = {0, 1, 0, 0}, .payload = 0, .stable = {}};
    const Operation impossible_cross_origin{
        .id = {.origin = 2, .sequence = 1}, .timestamp = 3, .dependencies = {0, 3, 0, 0}, .payload = 0, .stable = {}};
    const Operation known_cross_origin_gap{
        .id = {.origin = 2, .sequence = 1}, .timestamp = 6, .dependencies = {0, 3, 0, 0}, .payload = 0, .stable = {}};
    const bayou::Watermark impossible_seal{.origin = 1, .sequence = 2, .timestamp = 1};
    trace.require(replica->receive(impossible_hole, 1) == Result::Invalid, "admitted impossible causal hole");
    trace.require(replica->receive(impossible_cross_origin, 1) == Result::Invalid, "admitted impossible dependency");
    trace.require(replica->receive(impossible_seal, 1) == Result::Invalid, "admitted impossible seal");
    trace.require(replica->receive(first, 1) == Result::Applied, "rejected valid predecessor");
    trace.require(replica->receive(third_too_early, 2) == Result::Invalid, "admitted impossible same-origin gap");
    trace.require(replica->receive(known_cross_origin_gap, 2) == Result::Invalid,
                  "admitted impossible cross-origin gap");
    trace.require(replica->receive(bayou::Watermark{.origin = 1, .sequence = 3, .timestamp = 5}, 2) == Result::Invalid,
                  "admitted impossible operation-to-seal gap");
    trace.require(replica->receive(bayou::Watermark{.origin = 1, .sequence = 1, .timestamp = 4}, 2) == Result::Applied,
                  "rejected valid seal");
    trace.require(replica->receive(bayou::Watermark{.origin = 1, .sequence = 3, .timestamp = 5}, 3) == Result::Invalid,
                  "admitted impossible seal-to-seal gap");
    trace.require(replica->receive(bayou::Commit{.position = 0, .id = first.id}, 3) == Result::Applied,
                  "rejected valid commit");
    Replica::Compaction plan;
    trace.require(replica->prepare_compaction(1, plan, forget) == Result::Applied, "could not prepare base");
    trace.require(replica->apply_compaction(plan), "could not apply base");
    trace.require(replica->receive(known_cross_origin_gap, 4) == Result::Invalid, "ignored retired causal bound");

    auto other = create(3, history);
    const bayou::Watermark cutoff{.origin = 1, .sequence = 0, .timestamp = 10};
    const Operation below_cutoff{
        .id = {.origin = 2, .sequence = 1}, .timestamp = 9, .dependencies = {0, 1, 0, 0}, .payload = 0, .stable = {}};
    trace.require(other->receive(cutoff, 1) == Result::Applied, "rejected valid empty seal");
    trace.require(other->receive(below_cutoff, 2) == Result::Invalid, "admitted impossible dependency after seal");
    auto reversed = create(3, history);
    trace.require(reversed->receive(below_cutoff, 1) == Result::Applied, "rejected potentially valid dependency");
    trace.require(reversed->receive(cutoff, 2) == Result::Invalid, "admitted seal incompatible with dependency");
}

void reject_impossible_snapshots() {
    const Trace trace{.seed = 0, .round = 0, .attempts = {}};
    History history;
    auto replica = create(3, history);
    const Operation op{.id = {.origin = 1, .sequence = 1},
                       .timestamp = 1,
                       .dependencies = {},
                       .payload = 0,
                       .stable = {.authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1}};
    trace.require(replica->receive(op, 0) == Result::Applied, "rejected valid contribution");
    trace.require(replica->receive(bayou::Commit{.position = 0, .id = op.id}, 1) == Result::Applied,
                  "rejected valid commit");
    Replica::Compaction plan;
    trace.require(replica->prepare_compaction(1, plan, forget) == Result::Applied, "could not prepare base");

    auto invalid = plan;
    invalid.stable_components[0][1] = 100'000'000;
    invalid.stable_values[0] = invalid.stable_components[0][1];
    trace.require(!create(3, history)->restore_compaction(invalid), "accepted oversized writer contribution");
    invalid = plan;
    invalid.stable_components[1][1] = 1;
    invalid.stable_values[1] = 1;
    trace.require(!create(3, history)->restore_compaction(invalid), "accepted two effects from one operation");
    invalid.stable_components[1][1] = 0;
    invalid.stable_values[1] = 0;
    trace.require(!create(3, history)->restore_compaction(invalid), "accepted extra zero maximum");
    invalid = plan;
    ++invalid.publication_revision;
    trace.require(!create(3, history)->restore_compaction(invalid), "accepted revision without matching evidence");
    invalid = plan;
    invalid.seals[1] = {.origin = 1, .sequence = 1, .timestamp = 1};
    trace.require(!create(3, history)->restore_compaction(invalid), "accepted seal without matching revision");
    trace.require(create(3, history)->restore_compaction(plan), "rejected genuine snapshot");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        std::uint32_t seed{};
        const std::string_view value = argv[1];
        const auto result = std::from_chars(value.data(), value.data() + value.size(), seed);
        if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
            return 2;

        exercise(seed);
        return 0;
    }

    reject_impossible_records();
    reject_impossible_snapshots();
    unsigned late = 0;
    for (std::uint32_t seed = 0; seed < 2048; ++seed)
        late += exercise(seed);

    return late ? 0 : 1;
}
