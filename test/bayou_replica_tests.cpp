#include "bricks/tet/bayou/replica.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <cstdint>
#include <limits>

namespace bayou = bricks::tet::bayou;
using bayou::Authorization;
using bayou::OperationId;
using bayou::Result;

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": Bayou replica check failed\n";
        std::abort();
    }
}

struct State {
    std::array<char, 24> characters{};
    std::uint8_t size = 0;
    bool allowed = true;
    bool operator==(const State&) const = default;
};

void add(State& state, char ch) {
    state.characters[state.size++] = ch;
}

bool check(const State& state, const char& ch, const bayou::ExecutionContext&) {
    return ch != 'x' || state.allowed;
}

void apply(State& state, const char& ch, const bayou::ExecutionContext&) {
    if (ch == '!')
        state.allowed = false;

    add(state, ch);
}

void reconcile(State& state, const char& ch, const bayou::ExecutionContext& context) {
    add(state, context.late ? '<' : '?');
    add(state, ch);
}

constexpr bayou::Epoch<3> epoch{.epoch = 42, .members = {10, 20, 30}, .authority = 0};
constexpr bayou::Application<State, char> app{.initial = {}, .check = check, .apply = apply, .reconcile = reconcile};
constexpr std::array targets{bayou::Lattice::Counter, bayou::Lattice::Flag, bayou::Lattice::Maximum};
using Replica = bayou::Replica<State, char, 3, 12, 3>;
using Record = Replica::RecordType;
using Operation = Replica::OperationType;
static_assert(sizeof(Replica) < 2048);

Operation submit(Replica& replica, char value, std::uint32_t time, bayou::StableContribution stable = {}) {
    OperationId id{};
    require(replica.submit(value, time, stable, &id) == Result::Applied);
    return *replica.operation(id);
}

bool text(const State& state, const char* expected) {
    std::size_t offset = 0;
    while (expected[offset] != '\0') {
        if (offset >= state.size || state.characters[offset] != expected[offset])
            return false;

        ++offset;
    }

    return offset == state.size;
}

void convergence_and_transactional_ingress() {
    Replica a(epoch, 0, app, targets), b(epoch, 1, app, targets);
    const auto a1 = submit(a, 'A', 0);
    const auto a2 = submit(a, 'a', 1);
    const auto b1 = submit(b, 'B', 0);
    const auto b2 = submit(b, 'b', 1);
    const std::array orders{
        std::array{a1, a2, b1, b2},
        std::array{b2, a2, a1, b1},
        std::array{b1, a1, b2, a2},
    };
    for (const auto& order : orders) {
        Replica c(epoch, 2, app, targets);
        for (const auto& operation : order) {
            require(c.receive(operation, 0) == Result::Applied);
            require(c.receive(operation, 0) == Result::Duplicate);
        }

        require(text(c.view(), "ABab"));
        const auto c1 = submit(c, 'C', 0);
        const std::array<std::uint32_t, 3> deps{2, 2, 0};
        require(c1.timestamp == 3 && c1.dependencies == deps);
        auto conflicting = b1;
        conflicting.payload = '?';
        require(c.receive(conflicting, 0) == Result::Invalid);
        require(text(c.view(), "ABabC"));
    }

    Replica c(epoch, 2, app, targets);
    require(c.receive(b2, 0) == Result::Applied);
    require(c.progress().received[1] == 0 && text(c.view(), ""));
    auto bad = b1;
    bad.timestamp = 2;
    require(c.receive(bad, 0) == Result::Invalid);
    require(c.retained_operations() == 1 && text(c.view(), ""));
    require(c.receive(b1, 0) == Result::Applied);
    require(c.progress().received[1] == 2 && text(c.view(), "Bb"));
}

void seals_and_commitment() {
    Replica a(epoch, 0, app, targets), b(epoch, 1, app, targets), c(epoch, 2, app, targets);
    const auto a1 = submit(a, 'A', 0);
    require(b.seal(2, 0) == Result::Applied);
    const auto earlier = *b.latest_seal(1);
    const auto b1 = submit(b, 'B', 0);
    const auto b2 = submit(b, 'b', 0);
    require(b1.timestamp == 3 && b2.timestamp == 4);
    require(a.seal(5, 0) == Result::Applied);
    require(b.seal(5, 0) == Result::Applied);
    require(c.seal(5, 0) == Result::Applied);
    require(b.commit(0) == Result::NotAuthority);
    require(a.receive(*b.latest_seal(1), 0) == Result::Applied);
    require(a.receive(*c.latest_seal(2), 0) == Result::Applied);
    require(a.receive(b2, 0) == Result::Applied);
    require(a.commit(0) == Result::Waiting);
    require(a.receive(earlier, 0) == Result::Applied);
    bayou::Commit commit;
    require(a.commit(0, &commit) == Result::Applied && commit.id == a1.id);
    require(a.commit(0) == Result::Waiting);
    auto forged = b1;
    forged.timestamp = 2;
    require(a.receive(forged, 0) == Result::Invalid);
    require(a.receive(b1, 0) == Result::Applied);
    require(a.commit(0, &commit) == Result::Applied && commit.id == b1.id);
    require(a.commit(0, &commit) == Result::Applied && commit.id == b2.id);
    require(text(a.committed_view(), "ABb"));
    require(c.receive(commit, 0) == Result::Waiting);
    require(c.receive(a1, 0) == Result::Applied);
    require(c.receive(b1, 0) == Result::Applied);
    require(c.receive(b2, 0) == Result::Applied);
    require(c.receive(bayou::Commit{.position = 0, .id = a1.id}, 0) == Result::Applied);
    require(c.receive(bayou::Commit{.position = 0, .id = b1.id}, 0) == Result::Invalid);
    require(c.receive(bayou::Commit{.position = 1, .id = b2.id}, 0) == Result::Invalid);
    require(c.receive(bayou::Commit{.position = 1, .id = b1.id}, 0) == Result::Applied);
    require(c.receive(commit, 0) == Result::Applied);
    require(c.committed_view() == a.committed_view());
}

void timeout_late_and_stable() {
    const bayou::CommitPolicy policy{.select = bayou::CommitPolicy::watermark_then_timeout, .timeout = 5};
    Replica a(epoch, 0, app, targets, policy), b(epoch, 1, app, targets), c(epoch, 2, app, targets);
    const auto a1 = submit(a, '!', 0);
    const auto b1 = submit(b, 'x', 0, {.authorization = Authorization::Unconditional, .target = 0, .value = 2});
    const auto b2 = submit(b, 's', 0,
                           {.authorization = Authorization::Stable,
                            .target = 1,
                            .value = 1,
                            .threshold = 0,
                            .threshold_value = 3,
                            .requires_id = b1.id});
    require(text(b.view(), "xs"));
    require(b.stable_value(0) == 2 && b.stable_value(1) == 0);
    require(a.receive(b2, 1) == Result::Applied);
    require(a.commit(5) == Result::Applied);
    require(a.receive(b1, 6) == Result::Applied);
    require(text(a.view(), "!?xs"));
    require(a.receive(b1, 10) == Result::Duplicate);
    require(a.commit(10) == Result::Waiting); // b2 cannot jump its origin predecessor.
    require(a.commit(11) == Result::Applied);
    require(a.commit(11) == Result::Applied);
    const auto c1 = submit(c, 'C', 0, {.authorization = Authorization::Unconditional, .target = 0, .value = 1});
    require(a.receive(c1, 12) == Result::Applied);
    require(text(a.view(), "!?xs<C"));
    require(a.stable_value(0) == 3 && a.stable_value(1) == 1);
    require(a.stable_has(b2.id));
    require(a.commit(16) == Result::Waiting);
    require(a.commit(17) == Result::Applied);
    require(a.committed_id(0) == a1.id && a.committed_id(3) == c1.id);
    const auto maximum = std::numeric_limits<std::uint32_t>::max();
    require(a.submit('z', 18, {.authorization = Authorization::Unconditional, .target = 0, .value = maximum}) ==
            Result::Invalid);
    require(a.submit('z', 18, {.authorization = Authorization::Unconditional, .target = 2, .value = maximum}) ==
            Result::Applied);
    require(a.stable_value(2) == maximum);
}

struct Log {
    std::array<Record, 12> records{};
    std::array<std::uint32_t, 12> times{};
    std::size_t count = 0;
    Replica* live = nullptr;
    bayou::WriteResult outcome = bayou::WriteResult::Accepted;
};

bayou::WriteResult append(void* context, const Record& record, std::uint32_t now) {
    auto& log = *static_cast<Log*>(context);
    if (const auto* operation = std::get_if<Operation>(&record))
        require(!log.live->operation(operation->id));

    if (log.outcome != bayou::WriteResult::Accepted)
        return log.outcome;

    log.records[log.count] = record;
    log.times[log.count++] = now;
    return bayou::WriteResult::Accepted;
}

std::optional<bayou::StableContribution> resolve(const char& payload) {
    if (payload == 'S')
        return bayou::StableContribution{.authorization = Authorization::Unconditional, .target = 0, .value = 1};

    if (payload == 'A')
        return bayou::StableContribution{};

    return std::nullopt;
}

void bounded_journal_and_resolver() {
    constexpr bayou::Application<State, char> compiled{
        .initial = {}, .check = check, .apply = apply, .reconcile = reconcile, .resolve_stable = resolve};
    const bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 5};
    Log journal;
    Replica a(epoch, 0, compiled, targets, policy, append, &journal);
    journal.live = &a;
    journal.outcome = bayou::WriteResult::Full;
    require(a.submit('S', 1) == Result::Full && a.retained_operations() == 0);
    journal.outcome = bayou::WriteResult::Accepted;
    const auto stable = submit(a, 'S', 2);
    require(stable.id == (OperationId{.origin = 0, .sequence = 1}) && a.stable_value(0) == 1);
    require(a.commit(6) == Result::Waiting);
    require(a.commit(7) == Result::Applied);
    require(a.seal(9, 8) == Result::Applied);
    submit(a, 'A', 9);
    require(a.submit('X', 9) == Result::Invalid);
    Replica b(epoch, 1, compiled, targets);
    auto forged = stable;
    forged.stable = {};
    require(b.receive(forged, 2) == Result::Invalid);
    require(b.receive(stable, 2) == Result::Applied);
    Replica restored(epoch, 0, compiled, targets, policy);
    require(a.checkpoint_each(
        [&](const Record& record, std::uint32_t now) { return restored.restore(record, now) == Result::Applied; }));
    require(restored.view() == a.view() && restored.committed_view() == a.committed_view());
    require(restored.stable_value(0) == 1 && restored.latest_seal(0) == a.latest_seal(0));
    require(restored.commit(13) == Result::Waiting);
    require(restored.commit(14) == Result::Applied);
    require(submit(restored, 'A', 15).id == (OperationId{.origin = 0, .sequence = 3}));
    journal.outcome = bayou::WriteResult::Fault;
    require(a.submit('A', 10) == Result::JournalFault);
    require(a.submit('S', 10) == Result::JournalFault && a.retained_operations() == 2);
    require(!a.checkpoint_each([](const auto&, auto) { return true; }));

    bayou::Replica<State, char, 3, 1> bounded(epoch, 0, app, {}, policy);
    require(bounded.submit('A', 0) == Result::Applied);
    require(bounded.commit(5) == Result::Applied);
    require(bounded.submit('a', 5) == Result::Full);
    require(bounded.seal(2, 5) == Result::Applied);
    require(bounded.seal(3, 5) == Result::Full);
    require(text(bounded.committed_view(), "A"));
}

} // namespace

int main() {
    convergence_and_transactional_ingress();
    seals_and_commitment();
    timeout_late_and_stable();
    bounded_journal_and_resolver();
}
