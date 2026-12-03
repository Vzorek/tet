// Calls into runtime game logic per submission and per commit, counted rather than timed: on a board each call costs
// a few milliseconds, so the count is what decides how long a submission or a poll blocks. See
// tet/docs/replication.md#cost-of-admission-and-commitment.
#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/library.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using Game = bayou::SessionGame;
using Replica = bayou::SessionReplica;
constexpr std::uint32_t press = 1;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": replay benchmark check failed\n";
        std::abort();
    }
}

std::unique_ptr<Game> load(const bricks::tet::Library& library, std::uint64_t id, const char* hardware) {
    const auto index = bricks::tet::decode_package_index(library.package_source(id));
    const auto class_index = *index.find_class("player");
    const auto adapter = hardware ? index.adapter_range(class_index, hardware) : std::nullopt;
    return bayou::load_class<Game>(index, library.package_code(id), class_index, adapter, Game::arena_bytes);
}

/// Logic calls of each submission, reported at a few window sizes.
struct Series {
    std::vector<std::uint64_t> calls;

    void print(const char* name) const {
        std::cout << name << ": submissions " << calls.size();
        for (const std::size_t retained : {1u, 10u, 40u, 80u}) {
            if (retained <= calls.size())
                std::cout << ", at " << retained << " retained " << calls[retained - 1];
        }

        std::uint64_t total = 0;
        for (const auto call : calls)
            total += call;

        std::cout << ", total " << total << " calls\n";
    }
};

/**
 * A board in a full-root session: 80 presses wait for the root, which then commits them in their order. Counted on
 * the board's own game.
 */
void linked_device(const bricks::tet::Library& library, std::uint64_t package) {
    const auto player_game = load(library, package, "generic");
    const auto root_game = load(library, package, nullptr);
    constexpr bayou::Epoch<2> epoch{.epoch = 7, .members = {1, 2}, .authority = 0};
    Replica player(epoch, 1, player_game->application(), player_game->targets());
    Replica root(epoch, 0, root_game->application(), root_game->targets(), {.select = bayou::CommitPolicy::immediate});
    require(player.initialize(player_game->initial(), player_game->initial_targets()));
    require(root.initialize(root_game->initial(), root_game->initial_targets()));

    Series submissions;
    std::vector<Replica::OperationType> made;
    for (bayou::TimePoint now = 1; made.size() < 80; ++now) {
        const auto before = player_game->logic_calls();
        bayou::OperationId id;
        require(player.submit(player_game->record({press}, now, now), now, {}, &id) == bayou::Result::Applied);
        submissions.calls.push_back(player_game->logic_calls() - before);
        made.push_back(*player.operation(id));
    }

    submissions.print("full-root board, 80 presses");

    for (const auto& operation : made)
        require(root.receive(operation, 100) == bayou::Result::Applied);

    std::uint64_t total = 0;
    std::uint64_t worst = 0;
    for (bayou::Commit commit; root.commit(100, &commit) == bayou::Result::Applied;) {
        const auto before = player_game->logic_calls();
        require(player.receive(commit, 100) == bayou::Result::Applied);
        const auto calls = player_game->logic_calls() - before;
        total += calls;
        worst = std::max(worst, calls);
    }

    require(player.progress().committed == 80 && player.view() == root.view());
    std::cout << "full-root board, 80 commits received: total " << total << " calls, at most " << worst
              << " per commit\n";
}

/**
 * A board in a mini-root session of a pausable game, cut off from the root's clock: its presses stay undecided until
 * the journal is full. Then the root's clock covers them, every third is skipped, and the board commits the backlog
 * poll by poll.
 */
void solo_backlog(const bricks::tet::Library& library, std::uint64_t package) {
    const auto game = load(library, package, "generic");
    bool known = false;
    const bayou::OwnerSessionConfig config{
        .epoch = {.epoch = 7, .members = {1, 2}, .authority = 1},
        .local = 1,
        .class_id = 1,
        .package_id = package,
        .setup = {.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 7},
        .commitment = bayou::solo_commitment,
        .can_forget = [](void*, const Replica::OperationType&) { return true; },
        .mode = bayou::OwnerSessionConfig::Mode::Solo,
        .discard_paused = [&](bayou::TimePoint created, bayou::TimePoint) -> std::optional<bool> {
            if (!known)
                return std::nullopt;

            return created % 3 == 0;
        }};
    esp_partition_t flash(16 * 4096);
    auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
    bayou::DeviceSession session(*game, log, config);

    Series submissions;
    bayou::TimePoint now = 1;
    for (;; ++now) {
        const auto before = game->logic_calls();
        const auto result = session.submit({press}, now, now);
        if (result != bayou::Result::Applied) {
            require(result == bayou::Result::Full);
            break;
        }

        submissions.calls.push_back(game->logic_calls() - before);
    }

    submissions.print("mini-root board, undecided presses until the journal is full");

    const auto before = game->logic_calls();
    ++now;
    require(session.submit({press}, now, now) == bayou::Result::Full);
    std::cout << "mini-root board, a refused press: " << game->logic_calls() - before << " calls\n";

    known = true;
    std::uint64_t total = 0;
    std::uint64_t worst = 0;
    std::size_t polls = 0;
    const auto& history = session.replica();
    while (history.progress().committed < submissions.calls.size()) {
        const auto start = game->logic_calls();
        session.maintain(++now);
        const auto calls = game->logic_calls() - start;
        total += calls;
        worst = std::max(worst, calls);
        require(++polls < 1000);
    }

    require(history.view() == history.committed_view());
    std::cout << "mini-root board, committing the backlog: " << polls << " polls, total " << total << " calls, at most "
              << worst << " per poll\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    std::uint64_t schedule = 0;
    std::uint64_t pausable = 0;
    {
        bricks::tet::Library cache(&cache_a, &cache_b);
        schedule = cache.put(bricks::tet::test::read_package(argv[1], "schedule"));
        pausable = cache.put(bricks::tet::test::read_package(argv[1], "schedule-pausable"));
        cache.pin({schedule, pausable});
    }

    const bricks::tet::Library cache(&cache_a, &cache_b);
    linked_device(cache, schedule);
    solo_backlog(cache, pausable);
}
