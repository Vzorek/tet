#include "bricks/tet/bayou/replica.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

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

/**
 * Incremental admission and commitment against a straightforward oracle. The oracle folds the committed operations
 * from the initial state in commit order and the tentative ones, sorted, on top, as admission did before it became
 * incremental; it reads the replica only through its public interface. Three replicas exchange operations and commits
 * in random order, the authority commits out of order and skips some, and views are checked only now and then, so
 * that rebuilds stay pending across several steps.
 */
namespace differential {

struct Mix {
    std::uint32_t hash = 0;
    std::uint32_t applied = 0;
    std::uint32_t late = 0;
    std::uint32_t refused = 0;
    bool operator==(const Mix&) const = default;
};

bool check(const Mix& state, const std::uint32_t& value, const bayou::ExecutionContext&) {
    return (state.hash + value) % 5 != 0;
}

void apply(Mix& state, const std::uint32_t& value, const bayou::ExecutionContext&) {
    state.hash = state.hash * 31 + value;
    ++state.applied;
}

void reconcile(Mix& state, const std::uint32_t& value, const bayou::ExecutionContext& context) {
    state.hash = state.hash * 17 + value + (context.reason == bayou::Reason::Late ? 1000 : 0);
    state.late += context.late;
    state.refused += !context.late;
}

bool admit(const Mix& state, const std::uint32_t& value, const bayou::ExecutionContext&) {
    return (state.hash ^ value) % 7 != 0;
}

/// Commits some operations only after a while, so the authority commits past them.
bool hesitant(const bayou::CommitCandidate& candidate, const bayou::CommitContext& context, std::uint32_t) {
    return (candidate.id.sequence + candidate.id.origin) % 3 != 0 || context.now - candidate.first_received >= 20;
}

std::optional<bool> skip(void*, const bayou::Operation<std::uint32_t, 3>& operation, bayou::TimePoint) {
    return (operation.id.sequence * 7 + operation.id.origin) % 5 == 0;
}

constexpr bayou::Application<Mix, std::uint32_t> mix{
    .initial = {}, .check = check, .apply = apply, .reconcile = reconcile, .admit = admit};
using Mixed = bayou::Replica<Mix, std::uint32_t, 3, 64>;
using Op = Mixed::OperationType;

struct Key {
    std::uint32_t timestamp;
    bayou::Origin origin;
    std::uint32_t sequence;
    auto operator<=>(const Key&) const = default;
};

Key key(const Op& operation) {
    return {.timestamp = operation.timestamp, .origin = operation.id.origin, .sequence = operation.id.sequence};
}

void execute(Mix& state, const Op& operation, std::optional<Key> greatest) {
    const bool late = greatest && key(operation) < *greatest;
    bayou::ExecutionContext context{.id = operation.id, .timestamp = operation.timestamp, .late = late};
    context.reason = late ? bayou::Reason::Late : bayou::Reason::None;
    const bool passes = check(state, operation.payload, context);
    if (late || !passes) {
        if (!late)
            context.reason = bayou::Reason::DependencyCheck;

        reconcile(state, operation.payload, context);
    } else {
        apply(state, operation.payload, context);
    }
}

struct Expected {
    Mix committed;
    Mix view;
};

/// The committed state and the view by full replay, from what the replica reports about `made`.
Expected replay(const Mixed& replica, const std::vector<Op>& made) {
    Expected out{};
    std::optional<Key> greatest;
    for (std::uint32_t position = 0; position < replica.progress().committed; ++position) {
        const auto commit = *replica.committed(position);
        const auto& operation = *replica.operation(commit.id);
        if (!commit.discarded)
            execute(out.committed, operation, greatest);

        greatest = std::max(greatest.value_or(key(operation)), key(operation));
    }

    const auto ready = [&](const Op& operation, auto&& self) -> bool {
        for (bayou::Origin origin = 0; origin < 3; ++origin) {
            const auto sequence = operation.dependencies[origin];
            if (sequence == 0)
                continue;

            const auto* dependency = replica.operation({.origin = origin, .sequence = sequence});
            if (!dependency || !self(*dependency, self))
                return false;
        }

        return true;
    };

    std::vector<Op> tentative;
    for (const auto& operation : made) {
        if (replica.operation(operation.id) && !replica.is_committed(operation.id) && ready(operation, ready))
            tentative.push_back(operation);
    }

    std::sort(tentative.begin(), tentative.end(), [](const Op& a, const Op& b) { return key(a) < key(b); });
    out.view = out.committed;
    for (const auto& operation : tentative)
        execute(out.view, operation, greatest);

    return out;
}

void matches(const Mixed& replica, const std::vector<Op>& made) {
    const auto expected = replay(replica, made);
    require(replica.committed_view() == expected.committed);
    require(replica.view() == expected.view && replica.current() && replica.last_view() == expected.view);
}

void scenario(std::uint32_t seed) {
    std::uint64_t random = seed * 0x9e3779b97f4a7c15ull + 1;
    const auto draw = [&](std::uint32_t bound) {
        random = random * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(random >> 33) % bound;
    };

    constexpr bayou::Epoch<3> members{.epoch = 7, .members = {10, 20, 30}, .authority = 0};
    Mixed a(members, 0, mix, {}, {.select = hesitant}), b(members, 1, mix), c(members, 2, mix);
    a.bind_discard(skip, nullptr);
    std::array<Mixed*, 3> replicas{&a, &b, &c};
    std::vector<Op> made;
    std::vector<bayou::Commit> commits;
    std::array<std::size_t, 3> delivered_commits{};
    bayou::TimePoint now = 0;

    for (std::size_t step = 0; step < 160; ++step) {
        ++now;
        const auto action = draw(10);
        auto& replica = *replicas[draw(3)];
        if (action < 3 && made.size() < 48) {
            const auto value = draw(1000);
            const auto passes = admit(replay(replica, made).view, value, {});
            bayou::OperationId id;
            const auto result = replica.submit(value, now, {}, &id);
            require(result == (passes ? Result::Applied : Result::Invalid));

            if (result == Result::Applied)
                made.push_back(*replica.operation(id));

        } else if (action < 6 && !made.empty()) {
            const auto& operation = made[draw(static_cast<std::uint32_t>(made.size()))];
            if (operation.id.origin != replica.local_origin()) {
                const auto result = replica.receive(operation, now);
                require(result == Result::Applied || result == Result::Duplicate);
            }

        } else if (action == 6) {
            bayou::Commit commit;
            if (a.commit(now, &commit) == Result::Applied)
                commits.push_back(commit);

        } else if (action == 7 && &replica != &a) {
            const auto index = static_cast<std::size_t>(replica.local_origin());
            if (delivered_commits[index] < commits.size()) {
                const auto result = replica.receive(commits[delivered_commits[index]], now);
                require(result == Result::Applied || result == Result::Waiting);
                delivered_commits[index] += result == Result::Applied;
            }

        } else if (action == 8) {
            replica.refresh(draw(3));
        } else {
            matches(replica, made);
        }
    }

    // Everything everywhere, committed in full.
    for (std::size_t round = 0; round < 4; ++round) {
        for (auto* replica : replicas) {
            for (const auto& operation : made) {
                if (operation.id.origin != replica->local_origin())
                    replica->receive(operation, now);
            }
        }

        now += 100;
        for (bayou::Commit commit; a.commit(now, &commit) == Result::Applied;)
            commits.push_back(commit);

        for (auto* replica : {&b, &c}) {
            const auto index = static_cast<std::size_t>(replica->local_origin());
            while (delivered_commits[index] < commits.size() &&
                   replica->receive(commits[delivered_commits[index]], now) == Result::Applied)
                ++delivered_commits[index];
        }
    }

    for (auto* replica : replicas) {
        matches(*replica, made);
        require(replica->progress().committed == made.size());
        require(replica->view() == a.committed_view() && replica->committed_view() == a.committed_view());
    }
}

/// What each path executes: own submissions and first-in-order commits never replay the window.
void costs() {
    constexpr bayou::Epoch<3> members{.epoch = 7, .members = {10, 20, 30}, .authority = 0};
    Mixed a(members, 0, mix, {}, {.select = bayou::CommitPolicy::immediate}), b(members, 1, mix);
    std::vector<Op> made;
    bayou::TimePoint now = 0;

    // Each submission executes once, however many are tentative.
    for (std::uint32_t value = 1; made.size() < 20; ++value) {
        const auto before = a.executions();
        bayou::OperationId id;
        if (a.submit(value, ++now, {}, &id) != Result::Applied)
            continue;

        require(a.executions() - before == 1 && a.current());
        made.push_back(*a.operation(id));
    }

    // Commits in the view's order execute once each, the last one not at all: the view already holds it.
    for (std::size_t i = 0; i < made.size(); ++i) {
        const auto before = a.executions();
        require(a.commit(++now) == Result::Applied && a.current());
        require(a.executions() - before == (i + 1 < made.size() ? 1u : 0u));
    }

    matches(a, made);

    // A peer's older operations arriving after b's own leave b's view to rebuild, a few operations per refresh.
    for (std::uint32_t value = 1; b.retained_operations() < 3; ++value) {
        bayou::OperationId id;
        if (b.submit(value, ++now, {}, &id) == Result::Applied)
            made.push_back(*b.operation(id));
    }

    for (std::size_t i = 0; i < 5; ++i) {
        const auto before = b.executions();
        require(b.receive(made[i], ++now) == Result::Applied);
        require(b.executions() == before && !b.current());
    }

    const auto before = b.executions();
    require(!b.refresh(3) && b.executions() - before == 3 && !b.current());
    require(b.refresh(5) && b.executions() - before == 8 && b.current());
    matches(b, made);

    // An own submission while a rebuild is pending completes it first, so its guard sees the exact view. a's sixth
    // operation has b's newest timestamp and the lower origin, so it sorts before b's newest.
    bayou::OperationId id;
    for (std::uint32_t value = 100; b.retained_operations() < 9; ++value) {
        if (b.submit(value, ++now, {}, &id) == Result::Applied)
            made.push_back(*b.operation(id));
    }

    require(made.back().timestamp == made[5].timestamp);
    require(b.receive(made[5], ++now) == Result::Applied && !b.current());
    for (std::uint32_t value = 200; b.submit(value, ++now, {}, &id) != Result::Applied; ++value)
        require(b.current());

    made.push_back(*b.operation(id));
    matches(b, made);
}

/// A journal that has no room refuses before any execution and any guard.
struct NoRoom {
    static bayou::WriteResult persist(void*, const Mixed::RecordType&, bayou::TimePoint) {
        return bayou::WriteResult::Accepted;
    }

    static bool room(void* context, const Mixed::RecordType&, bayou::TimePoint) {
        return !*static_cast<bool*>(context);
    }
};

void refusal_before_execution() {
    constexpr bayou::Epoch<3> members{.epoch = 7, .members = {10, 20, 30}, .authority = 0};
    bool full = false;
    Mixed a(members, 0, mix, {}, {}, NoRoom::persist, &full);
    a.bind_room(NoRoom::room);
    require(a.submit(1, 1) == Result::Applied && a.executions() == 1);
    full = true;
    require(a.submit(2, 2) == Result::Full && a.executions() == 1 && a.retained_operations() == 1);
}

} // namespace differential

void incremental_view_matches_full_replay() {
    for (std::uint32_t seed = 1; seed <= 300; ++seed)
        differential::scenario(seed);

    differential::costs();
    differential::refusal_before_execution();
}

} // namespace

/// An application whose events keep a final part (`apply` always runs) and whose tentative part the authority judges:
/// a dropped one runs `reconcile` instead, as a JsGame class with final local effects does.
bool judged_check(const State&, const char&, const bayou::ExecutionContext& context) {
    return !context.dropped;
}

void judged_commits() {
    constexpr bayou::Application<State, char> judged{
        .initial = {}, .check = judged_check, .apply = apply, .reconcile = reconcile};
    const bayou::CommitPolicy policy{.select = bayou::CommitPolicy::watermark_then_timeout, .timeout = 1};
    Replica a(epoch, 0, judged, targets, policy), c(epoch, 2, judged, targets);
    // The authority drops `g` (its tentative part fails on the committed state) and keeps everything else.
    a.bind_judge(
        [](void*, const State&, const Operation& operation, const bayou::ExecutionContext&) {
            return operation.payload == 'g';
        },
        nullptr);

    const auto k = submit(a, 'k', 0);
    const auto g = submit(a, 'g', 0);
    bayou::Commit first, second;
    require(a.commit(10, &first) == Result::Applied && first.id == k.id && !first.dropped);
    require(a.commit(10, &second) == Result::Applied && second.id == g.id && second.dropped && !second.discarded);
    require(text(a.committed_view(), "k?g"));
    require(a.view() == a.committed_view());

    // Another replica executes the commit with the verdict, so both reach the same committed state.
    require(c.receive(k, 0) == Result::Applied && c.receive(g, 0) == Result::Applied);
    require(text(c.view(), "kg"));
    require(c.receive(first, 0) == Result::Applied && c.receive(second, 0) == Result::Applied);
    require(c.committed_view() == a.committed_view() && c.view() == a.view());
}

int main() {
    convergence_and_transactional_ingress();
    seals_and_commitment();
    timeout_late_and_stable();
    bounded_journal_and_resolver();
    incremental_view_matches_full_replay();
    judged_commits();
}
