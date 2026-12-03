#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "support/runtime_packages.hpp"

#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <source_location>

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": node session check failed\n";
        std::abort();
    }
}

// The scoped example's stable setup keys: fnv1a32("tet.setup:" + name) | 0x80000000.
constexpr std::uint32_t team_key = 0xdd0e9ae0, season_key = 0xf568ac3c;

struct Flash {
    esp_partition_t control{8 * 4096}, journal{8 * 4096}, a{32 * 4096}, b{32 * 4096};
    tet::Node::Storage storage() {
        return {&control, &journal, &a, &b};
    }
};

/// A traffic class that always has one frame of its own tag, and consumes frames carrying that tag.
class TaggedTraffic final : public bayou::HistoryRouter::Traffic {
  public:
    explicit TaggedTraffic(std::uint8_t tag) : m_tag(tag) {}

    unsigned _received = 0;

    bool receive(std::uint64_t, std::span<const std::uint8_t> bytes, std::uint64_t) override {
        if (bytes.empty() || bytes[0] != m_tag)
            return false;

        ++_received;
        return true;
    }

    std::optional<std::size_t> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        output[0] = m_tag;
        return 1;
    }

  private:
    std::uint8_t m_tag;
};

/**
 * Further traffic classes share the router's one-packet-per-second budget in round-robin order, also in a mini-root
 * session where no history datagram is routed, and frames the histories do not take are offered to them.
 */
void router_shares_budget_with_traffic() {
    bayou::HistoryRouter router(5, false);
    std::vector<std::uint8_t> sent;
    unsigned clock_reads = 0;
    const auto now = [&] {
        ++clock_reads;
        return bayou::TimePoint{0};
    };
    router.send = [&](const auto& bytes) { sent.push_back(bytes.at(0)); };
    router.open(9, false);
    router.poll(0, now);
    require(sent.empty() && clock_reads == 0);

    TaggedTraffic first(0xa1), second(0xa2);
    router.attach(first);
    router.attach(second);

    for (const std::uint64_t local_ms : {0, 500, 1000, 1999, 2000})
        router.poll(local_ms, now);

    require((sent == std::vector<std::uint8_t>{0xa1, 0xa2, 0xa1}));

    const std::array<std::uint8_t, 2> carried{0xa2, 0}, unknown{0x33, 0};
    std::array<std::uint8_t, 12> history{};
    history[0] = 0xb4;
    require(router.receive(9, carried, 0, now) && second._received == 1);
    require(!router.receive(9, unknown, 0, now));
    require(!router.receive(9, history, 0, now) && first._received == 0 && second._received == 1);
}

/**
 * In a mini-root session a board is the only writer of its history: it commits each event itself and compacts without
 * an archive, so play goes on across restarts with no Full, no history traffic and the same state after recovery.
 */
void mini_root_board_commits_its_own_history(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "solo");
    require(tet::decode_package_index(bytes).required_root == tet::RootType::Mini);

    Flash root_flash, player_flash;
    tet::Node mini(root_flash.storage(), 33, "generic", 184, true, [] { return 12; });
    const auto game = mini.library().put(bytes);
    require(mini.can_host(game));

    const auto setup_id = mini.library().put(tet::encode(tet::Setup{.name = "solo",
                                                                    .revision = 1,
                                                                    .game = tet::decode_package_index(bytes).name,
                                                                    .entries = {{.mac = 44, .class_name = "player"}}}));
    const auto session_id = mini.create_session(setup_id, 0);
    require(mini.owner(2) == nullptr);

    // Event codes follow the sorted event names: discover, earn, spend.
    constexpr std::uint32_t discover = 1, earn = 2, spend = 3;
    std::uint32_t coins = 0, discoveries = 0, events = 0;
    std::uint64_t now = 1;
    unsigned history_packets = 0;

    for (unsigned boot = 0; boot < 6; ++boot) {
        tet::Node player(player_flash.storage(), 44, "generic", 184, false, [] { return 13; });
        player.send =
            player.send_nearby = [&](const auto& packet) { history_packets += !packet.empty() && packet[0] == 0xb4; };

        if (boot == 0) {
            player.library().put(bytes);
            player.library().put(mini.library().read(setup_id));
            player.library().put(mini.library().read(session_id));
            mini.send = mini.send_nearby = [&](const auto& packet) { player.receive(33, packet, now); };
            mini.start(now);
        }

        player.poll(++now);
        require(player.status() == tet::Node::Status::Loaded);
        require(player.owner(2)->progress().committed == events);
        require(player.owner(2)->view()[0] == coins && player.owner(2)->stable_value(0) == discoveries);
        require(player.render(now) == std::to_string(coins));

        // A spend without coins is refused at admission; it is never admitted to be merged later.
        if (boot == 0)
            require(player.submit(2, {spend}, ++now) == bayou::Result::Invalid && player.owner(2)->view()[0] == 0);

        for (unsigned i = 0; i < 100; ++i) {
            const std::uint32_t event = i % 4 == 3 ? discover : i % 4 == 2 ? spend : earn;
            now += 10;
            require(player.submit(2, {event}, now) == bayou::Result::Applied);

            coins += event == earn ? 1 : event == spend ? -1 : 0;
            discoveries += event == discover;
            ++events;

            if (i % 7 == 0)
                player.poll(now);
        }

        // The working window holds eight operations; 100 events per boot fit only because committed ones retire.
        require(player.owner(2)->retained_operations() < 8);
        require(player.owner(2)->progress().committed == events);
        require(player.owner(2)->view()[0] == coins && player.owner(2)->stable_value(0) == discoveries);
    }

    require(events == 600 && history_packets == 0);
}

/**
 * The root resolves the environment start values once, and every owner starts from them: both players and the root's
 * own singleton instance. The root plays its part with its own engine; it has no adapter for a laptop, so it runs
 * headless, while the player class is replayed by a logic-only resident engine.
 */
void environment_is_shared(const std::string& packages, const std::filesystem::path& directory) {
    const auto bytes = tet::test::scoped_package(
        packages, {.code = 131074, .kind = tet::PackageIndex::InitKind::Random, .a = 1000, .b = 2000});
    const auto name = tet::decode_package_index(bytes).name;
    Flash root_flash, red_flash, blue_flash;
    // One resident engine replays the players; the root's own part has another.
    auto services = bayou::file_root_services(directory / "environment",
                                              {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                               .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});
    tet::Node root(
        root_flash.storage(), 11, "laptop", 184, true, [] { return 0x0123456789abcdefull; }, tet::RootType::Full,
        services);
    tet::Node red(red_flash.storage(), 22, "generic", 184, false, [] { return 9; });
    tet::Node blue(blue_flash.storage(), 33, "generic", 184, false, [] { return 10; });
    const tet::Setup setup{.name = "environment",
                           .revision = 1,
                           .game = name,
                           .entries = {{.mac = 11, .class_name = "root", .values = {{.key = season_key, .value = 5}}},
                                       {.mac = 22, .class_name = "player", .values = {{.key = team_key, .value = 0}}},
                                       {.mac = 33, .class_name = "player", .values = {{.key = team_key, .value = 1}}}}};
    const auto setup_id = root.library().put(tet::encode(setup));
    root.library().put(bytes);

    const auto warnings = root.check_setup(setup_id);
    require(warnings.size() == 2 && warnings[0].warning() && warnings[1].warning());

    auto wrong = setup;
    wrong.revision = 2;
    wrong.entries[1].values[0].value = 2;
    wrong.entries[2].class_name = "ghost";
    std::string refused;
    try {
        root.create_session(root.library().put(tet::encode(wrong)), 0);
    } catch (const std::runtime_error& error) {
        refused = error.what();
    }

    require(refused == "invalid setup: device 000000000016: setup key team value 2 is outside 0..1; "
                       "device 000000000021: unknown class ghost");
    require(root.device().state().seq == 0);

    std::uint64_t now = 0;
    root.send = root.send_nearby = [&](const auto& packet) {
        red.receive(11, packet, now);
        blue.receive(11, packet, now);
    };
    red.send = red.send_nearby = [&](const auto& packet) { root.receive(22, packet, now); };
    blue.send = blue.send_nearby = [&](const auto& packet) { root.receive(33, packet, now); };

    const auto session_id = root.create_session(setup_id, 0);
    const auto session = tet::decode_session(root.library().read(session_id));
    require(session.environment.size() == 1 && session.environment[0].code == 131074);
    const auto start = session.environment[0].value;
    require(start >= 1000 && start <= 2000);
    require(start ==
            bricks::tet::bayou::detail::bounded_capture(tet::environment_word(session.nonce, 131074), 1000, 2000));

    for (auto* player : {&red, &blue}) {
        player->library().put(bytes);
        player->library().put(tet::encode(setup));
        player->library().put(root.library().read(session_id));
    }

    for (; now < 3000; now += 100) {
        root.poll(now);
        red.poll(now);
        blue.poll(now);
    }

    require(root.problem().empty() && red.problem().empty() && blue.problem().empty());
    require(root.status() == tet::Node::Status::Loaded && red.status() == tet::Node::Status::Loaded);
    require(root.owner(2)->stable_value(0) == start && root.owner(3)->stable_value(0) == start &&
            root.owner(4)->stable_value(0) == start);
    require(red.owner(3)->stable_value(0) == start && blue.owner(4)->stable_value(0) == start);
    require(!root.render(0) && !root.input("storm", now));

    root.start(now);
    for (const auto end = now + 2000; now < end; now += 100) {
        root.poll(now);
        red.poll(now);
        blue.poll(now);
    }

    // The root's own part runs: it submits through its own engine.
    require(root.submit(2, {1}, now) == bayou::Result::Applied);
    require(red.submit(3, {2}, now) == bayou::Result::Applied);
    for (const auto end = now + 40'000; now < end; now += 100) {
        root.poll(now);
        red.poll(now);
        blue.poll(now);
    }

    require(root.owner(3)->view() == red.owner(3)->view() && root.owner(3)->stable_value(0) == start + 1);
    require(root.owner(2)->view()[1] == 100);
}

/**
 * Game time through Node. The renderer sees it stand still during a pause. A player that has not heard of a pause
 * keeps counting, records that game time with its event, and the root keeps the result after reconciliation. Timers
 * fire at the recorded game time, and restart reproduces every recorded time.
 */
void timers_follow_game_time(const std::string& packages, const std::filesystem::path& directory) {
    const auto bytes = tet::test::read_package(packages, "timers");
    const auto name = tet::decode_package_index(bytes).name;
    const auto services = [&] {
        return bayou::file_root_services(directory / "timers", {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                                .total_arena_bytes = bayou::SessionGame::arena_bytes});
    };
    const bayou::OperationId opened{.origin = 1, .sequence = 1}, scored{.origin = 1, .sequence = 2};
    Flash root_flash, player_flash;
    std::optional<bayou::SessionGame::Payload> recorded_open, recorded_score;

    {
        tet::Node root(
            root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services());
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        const tet::Setup setup{
            .name = "timers", .revision = 1, .game = name, .entries = {{.mac = 22, .class_name = "player"}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        root.library().put(bytes);
        player.library().put(bytes);
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        root.send = root.send_nearby = [&](const auto& packet) {
            if (!partition)
                player.receive(11, packet, now);
        };
        player.send = player.send_nearby = [&](const auto& packet) {
            if (!partition)
                root.receive(22, packet, now);
        };
        const auto run = [&](std::uint64_t until) {
            for (; now < until; now += 100) {
                root.poll(now);
                player.poll(now);
            }
        };

        player.library().put(root.library().read(root.create_session(setup_id, 0)));
        run(1000);
        require(root.problem().empty() && player.problem().empty());
        root.start(now);
        require(player.render(5000) == "t=4000 now=5000 presses=0 since=5000 opened=0 score=0");

        // The door's timer holds from ten seconds of game time on.
        require(!player.input("open", 10'999) && player.owner(2)->view()[0] == 0);

        // Cut off, the player has not heard of the root's pause and keeps counting. The timers game does not allow
        // pausing; Device::pause stands in for the pause a root restart makes, which every game has.
        partition = true;
        root.device().pause(6000);
        require(player.render(12'000) == "t=11000 now=12000 presses=1 since=1001 opened=0 score=0");
        require(player.input("open", 12'000) && player.owner(2)->view()[0] == 1);
        recorded_open = player.owner(2)->operation(opened)->payload;
        require(recorded_open == bayou::SessionGame::Payload{1, 11'000, 0, 0});

        // Reconciliation keeps the result: the root replays the recorded time, not its own timeline.
        partition = false;
        now = 12'000;
        run(50'000);
        require(root.owner(2)->view()[0] == 1 && root.owner(2)->progress().committed == 1);
        require(root.owner(2)->operation(opened)->payload == *recorded_open);

        // Having heard of the pause, the player's game time stands still until the root starts again.
        require(player.render(now) == "paused t=5000 now=50000 presses=2 since=38000 opened=1 score=0");
        root.start(now);
        const auto resumed = now;
        require(player.render(resumed + 1000) == "t=6000 now=51000 presses=2 since=39000 opened=1 score=0");

        // The score timer fires at one minute of recorded game time and not a millisecond earlier.
        require(!player.input("score", resumed + 54'999));
        require(player.input("score", resumed + 55'000));
        recorded_score = player.owner(2)->operation(scored)->payload;
        require(recorded_score == bayou::SessionGame::Payload{2, 3, 60'000, 0});
        run(resumed + 100'000);
        require(root.owner(2)->view() == player.owner(2)->view() && root.owner(2)->view()[1] == 3);
        require(root.owner(2)->progress().committed == 2 && player.owner(2)->progress().committed == 2);
    }

    // Restart: both recover the recorded times from storage, with the same results.
    tet::Node root(root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services());
    tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
    root.poll(0);
    player.poll(0);
    require(root.problem().empty() && player.problem().empty());
    require(root.owner(2)->view() == player.owner(2)->view() && player.owner(2)->view()[1] == 3);
    require(root.owner(2)->operation(opened)->payload == *recorded_open);
    require(root.owner(2)->operation(scored)->payload == *recorded_score);
}

// The schedule example: events by sorted name, fields by sorted name with the due times after them.
constexpr std::uint32_t press = 1, ring = 2, start = 3, tick = 5;
constexpr std::size_t presses = 1, rings = 2, ticks = 3, ring_due = 4, tick_due = 5;

/// A mini root (MAC 33) and one board (MAC 44) playing the player, wired both ways unless `partition` is set.
struct MiniField {
    explicit MiniField(const std::vector<std::uint8_t>& package) : bytes(package) {
        const auto setup_id =
            mini.library().put(tet::encode(tet::Setup{.name = "schedule",
                                                      .revision = 1,
                                                      .game = tet::decode_package_index(bytes).name,
                                                      .entries = {{.mac = 44, .class_name = "player"}}}));
        mini.library().put(bytes);
        session = mini.library().read(mini.create_session(setup_id, 0));
        setup = mini.library().read(setup_id);
        mini.send = mini.send_nearby = [this](const auto& packet) {
            if (!partition && player)
                player->receive(33, packet, local());
        };
        boot(true);
    }

    /// The board's own clock, which starts at 0 when it boots.
    std::uint64_t local() const {
        return now - booted;
    }

    /// A board restart keeps its flash and loses everything else, its clock included.
    void boot(bool first = false) {
        booted = now;
        player.reset();
        player = std::make_unique<tet::Node>(player_flash.storage(), 44, "generic", 184, false, [] { return 13; });
        player->send = player->send_nearby = [this](const auto& packet) {
            if (!partition)
                mini.receive(44, packet, now);
        };

        if (first) {
            player->library().put(bytes);
            player->library().put(setup);
            player->library().put(session);
        }
    }

    /// Polls both boards every 100 ms, noting the most operations one poll of the player executed.
    void run(std::uint64_t until) {
        for (; now < until; now += 100) {
            mini.poll(now);
            const auto* own = player->owner(2);
            const auto before = own ? own->executions() : 0;
            player->poll(local());

            if (own)
                worst_poll = std::max(worst_poll, own->executions() - before);
        }
    }

    bool input(const std::string& event) {
        return player->input(event, local());
    }

    const bayou::SessionReplica& history() const {
        return *player->owner(2);
    }

    std::vector<std::uint8_t> bytes, session, setup;
    Flash root_flash, player_flash;
    tet::Node mini{root_flash.storage(), 33, "generic", 184, true, [] { return 12; }};
    std::unique_ptr<tet::Node> player;
    std::uint64_t now = 0;
    std::uint64_t booted = 0;
    bool partition = false;
    std::uint64_t worst_poll = 0;
};

/**
 * Scheduled events through Node, in a mini-root session where the board commits its own history. A press rings 30 s of
 * game time later, exactly then: the board submits the ring itself when its game time gets there. A started tick
 * repeats every 10 s, three times, and stops. The pending times are replicated state, so a board restarted between
 * ticks recovers them and fires on time, with the same state.
 */
void schedule_through_node(const std::string& packages) {
    MiniField field(tet::test::read_package(packages, "schedule"));
    field.run(1000);
    field.mini.start(field.now);
    field.run(3000);
    require(field.player->status() == tet::Node::Status::Loaded && field.player->problem().empty());

    // Game time on both boards is the local clock less 1000 ms; the press records 2000 and rings at 32,000.
    require(field.player->input("press", field.now));
    require(field.history().view()[ring_due] == 32'000);
    field.run(32'999);
    field.player->poll(32'999);
    require(field.history().view()[rings] == 0);
    field.player->poll(33'000);
    require(field.history().view()[rings] == 1 && field.history().view()[ring_due] == 0);
    const auto* rang = field.history().operation({.origin = 1, .sequence = 2});
    require(rang && rang->payload == bayou::SessionGame::Payload{ring, 32'000});
    require(field.history().progress().committed == 2);

    // A periodic flow: three ticks, 10 s apart, from game time 34,000.
    field.now = 33'000;
    field.run(35'000);
    require(field.player->input("start", field.now) && field.history().view()[tick_due] == 44'000);
    field.run(45'100);
    require(field.history().view()[ticks] == 1 && field.history().view()[tick_due] == 54'000);

    // Restarted between ticks, the board recovers the pending time and fires on time.
    const auto before = field.history().view();
    field.boot();
    field.player->poll(field.local());
    require(field.history().view() == before);
    field.run(54'900);
    require(field.history().view()[ticks] == 1);
    field.run(55'100);
    require(field.history().view()[ticks] == 2);
    field.run(66'000);
    require(field.history().view()[ticks] == 3 && field.history().view()[tick_due] == 74'000);

    // No ticks are left, so the due tick fails its guard; the board submits nothing more.
    const auto made = field.history().progress().received[1];
    field.run(130'000);
    require(field.history().view()[ticks] == 3 && field.history().progress().received[1] == made);
    require(field.history().progress().committed == made);
}

/// The error an action throws, or empty.
std::string refusal(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::runtime_error& error) {
        return error.what();
    }

    return {};
}

/**
 * A game that does not allow pausing: the root refuses to pause its run, and to reload it while it runs, and run
 * control stays running. Its events record no creation time.
 */
void unpausable_session_refuses_pause(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "schedule");
    const auto name = tet::decode_package_index(bytes).name;
    require(!tet::decode_package_index(bytes).allow_pause);
    MiniField field(bytes);
    field.run(1000);
    require(refusal([&] { field.mini.pause(field.now); }) == "game " + name + " does not allow pausing");
    field.mini.start(field.now);
    field.run(3000);
    require(field.player->input("press", field.now));
    require(field.history().operation({.origin = 1, .sequence = 1})->payload[2] == 0);

    const auto session = field.mini.device().state().session;
    require(refusal([&] { field.mini.pause(field.now); }) == "game " + name + " does not allow pausing");
    require(refusal([&] { field.mini.load_session(session, field.now); }) ==
            "game " + name + " does not allow pausing");
    field.run(5000);
    require(field.mini.device().state().timeline.running() && field.player->device().active());
}

/**
 * Events a partitioned board made while the root had paused the run of a pausable game, under a full root: the root
 * commits them as skipped, and the board's history agrees. The board's game time goes back when it hears of the
 * pause, and a later event records the lower time. An event the root submits into the board's history records the
 * root's game time.
 */
void paused_events_under_full_root(const std::string& packages, const std::filesystem::path& directory) {
    const auto bytes = tet::test::read_package(packages, "schedule-pausable");
    const auto name = tet::decode_package_index(bytes).name;
    require(tet::decode_package_index(bytes).allow_pause);
    const auto services = [&] {
        return bayou::file_root_services(directory / "pausable",
                                         {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                          .total_arena_bytes = bayou::SessionGame::arena_bytes});
    };
    const bayou::OperationId before_pause{.origin = 1, .sequence = 1}, during_pause{.origin = 1, .sequence = 2},
        after_pause{.origin = 1, .sequence = 3}, by_root{.origin = 0, .sequence = 1};
    Flash root_flash, player_flash;
    bayou::SessionGame::State final{};

    {
        tet::Node root(
            root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services());
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        const tet::Setup setup{
            .name = "paused", .revision = 1, .game = name, .entries = {{.mac = 22, .class_name = "player"}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        root.library().put(bytes);
        player.library().put(bytes);
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        root.send = root.send_nearby = [&](const auto& packet) {
            if (!partition)
                player.receive(11, packet, now);
        };
        player.send = player.send_nearby = [&](const auto& packet) {
            if (!partition)
                root.receive(22, packet, now);
        };
        const auto run = [&](std::uint64_t until) {
            for (; now < until; now += 100) {
                root.poll(now);
                player.poll(now);
            }
        };

        player.library().put(root.library().read(root.create_session(setup_id, 0)));
        run(1000);
        root.start(now);
        run(3000);
        require(root.problem().empty() && player.problem().empty());
        require(player.input("press", now));

        // Cut off, the player does not hear that the root pauses at 5000, and presses again at 8000.
        partition = true;
        root.pause(5000);
        require(player.render(8000) == "t=7000 presses=1 rings=0 ticks=0 left=0");
        require(player.input("press", 8000) && player.owner(2)->view()[presses] == 2);
        const auto unheard = player.owner(2)->operation(during_pause)->payload;
        require(unheard[1] == 7000 && unheard[2] == 8001);

        partition = false;
        now = 8000;
        run(50'000);
        const auto& history = *root.owner(2);
        require(history.progress().committed == 2 && player.owner(2)->progress().committed == 2);
        require(history.discarded(during_pause) && !history.discarded(before_pause));
        require(player.owner(2)->discarded(during_pause));
        require(history.view()[presses] == 1 && player.owner(2)->view() == history.view());

        // Having heard of the pause, the player's game time went back from 7000 to 4000, and stays there.
        require(player.render(now) == "paused t=4000 presses=1 rings=0 ticks=0 left=0");
        root.start(now);
        run(now + 2000);
        require(player.input("press", now));
        require(player.owner(2)->operation(after_pause)->payload[1] == 6000);

        // The root submits into the player's history with its own game time, 6100 a poll later.
        require(root.submit(2, {press}, now) == bayou::Result::Applied);
        require(root.owner(2)->operation(by_root)->payload[1] == root.device().game_time(now));
        run(now + 20'000);
        require(root.owner(2)->progress().committed == 4 && player.owner(2)->view() == root.owner(2)->view());
        require(root.owner(2)->view()[presses] == 3);
        final = root.owner(2)->view();
    }

    // Both recover the same state from storage, skipped events still skipped.
    tet::Node root(root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services());
    tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
    root.poll(0);
    player.poll(0);
    require(root.problem().empty() && player.problem().empty());
    require(root.owner(2)->view() == final && player.owner(2)->view() == final);
}

/**
 * A pausable game under a mini root: the board commits its own history, but an event only once a clock announcement
 * of the root has told it the timeline up to the event's time; until then the event stays tentative. A board cut off
 * from the root therefore fills its window and gets Full (owner-accepted), and once it hears the root again it commits
 * what was made while the run was running and skips what was made during the pause it had not heard of.
 */
void paused_events_under_mini_root(const std::string& packages) {
    MiniField field(tet::test::read_package(packages, "schedule-pausable"));
    field.run(1000);
    field.mini.start(field.now);
    field.run(3000);

    // The press waits for the root's next clock announcement, at most an interval of 2 s away.
    require(field.player->input("press", field.now));
    require(field.history().progress().committed == 0 && field.history().view()[presses] == 1);
    field.run(6000);
    require(field.history().progress().committed == 1 && field.history().committed_view()[presses] == 1);

    // Cut off: the root pauses at 7000; the board, unaware, presses at 9000 and keeps it tentative.
    field.partition = true;
    field.mini.pause(7000);
    field.now = 9000;
    require(field.player->input("press", field.now));
    field.run(20'000);
    require(field.history().progress().committed == 1 && field.history().view()[presses] == 2);

    // Nothing is committed while cut off, so the window fills and inputs are refused.
    // Each press executes once, not once per press already waiting.
    unsigned admitted = 1;
    for (auto executions = field.history().executions();
         admitted < 400 && field.player->input("press", field.now += 10); executions = field.history().executions()) {
        require(field.history().executions() - executions == 1);
        ++admitted;
    }

    // 80 on the host: each tentative press holds its record and its commit reserve in the checkpoint budget.
    require(admitted == 80);
    require(!field.player->input("press", field.now += 10));

    // Back in range: everything made after the pause is skipped, and the window empties.
    // Skipping them executes nothing, and no poll executes more than its budget.
    field.partition = false;
    field.worst_poll = 0;
    field.run(field.now + 30'000);
    require(field.worst_poll <= bayou::execution_budget);
    const auto progress = field.history().progress();
    require(progress.committed == progress.received[1] && progress.committed == 1 + admitted);
    require(field.history().view()[presses] == 1 && field.history().retained_operations() < 8);

    // Running again, presses count once the root confirms them.
    field.mini.start(field.now);
    field.run(field.now + 1000);
    require(field.player->input("press", field.now));
    field.run(field.now + 5000);
    require(field.history().committed_view()[presses] == 2);
}

/// A stable contribution cannot be taken back, so a pausable game with stable events does not load.
void pausable_refuses_stable_events(const std::string& packages) {
    auto bytes = tet::test::read_package(packages, "mini");
    const auto name = tet::decode_package_index(bytes).name;
    bytes[8 + name.size()] = 1;
    MiniField field(bytes);
    field.run(1000);
    require(field.player->status() == tet::Node::Status::Failed);
    require(field.player->problem() == "a pausable game cannot have stable events: their effect cannot be taken back");
}

int main(int argc, char** argv) {
    require(argc == 2);
    router_shares_budget_with_traffic();
    mini_root_board_commits_its_own_history(argv[1]);
    const auto bytes = tet::test::read_package(argv[1], "combat");
    const auto package = tet::decode_package_index(bytes);
    require(!package.allow_pause);
    const auto directory = std::filesystem::temp_directory_path() / ("tet-node-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    schedule_through_node(argv[1]);
    unpausable_session_refuses_pause(argv[1]);
    paused_events_under_full_root(argv[1], directory);
    paused_events_under_mini_root(argv[1]);
    pausable_refuses_stable_events(argv[1]);

    {
        Flash flash;
        tet::Node mini(flash.storage(), 33, "generic", 184, true, [] { return 12; });
        const auto full_id = mini.library().put(bytes);
        require(!mini.can_host(full_id));
        const auto mini_bytes = tet::test::read_package(argv[1], "mini");
        const auto mini_package = tet::decode_package_index(mini_bytes);
        const auto mini_id = mini.library().put(mini_bytes);
        require(mini.can_host(mini_id));
        const auto setup_id =
            mini.library().put(tet::encode(tet::Setup{.name = "mini",
                                                      .revision = 1,
                                                      .game = mini_package.name,
                                                      .entries = {{.mac = 44, .class_name = "player"}}}));
        const auto session_id =
            mini.library().put(tet::encode(tet::Session{.nonce = 12, .game = mini_id, .setup = setup_id, .root = 33}));
        Flash player_flash;
        tet::Node player(player_flash.storage(), 44, "generic", 184, false, [] { return 13; });
        player.library().put(mini_bytes);
        player.library().put(mini.library().read(setup_id));
        player.library().put(mini.library().read(session_id));
        mini.send = mini.send_nearby = [&](const auto& packet) { player.receive(33, packet, 0); };
        mini.load_session(session_id, 0);
        mini.poll(0);
        require(mini.problem().empty());
        require(mini.owner(2) == nullptr);
        mini.start(1);
        player.poll(1);
        require(player.problem().empty());
        unsigned history_packets = 0;
        player.send = [&](const auto&) { ++history_packets; };
        // Each board commits and compacts its own history under a mini-root, so play continues far past the window.
        for (unsigned i = 0; i < 150; ++i) {
            require(player.submit(2, {1}, 100 * i + 2) == bayou::Result::Applied);
            player.poll(100 * i + 50);
        }

        player.poll(40000);
        require(history_packets == 0);
        require(player.owner(2)->progress().committed == 150);
        require(player.owner(2)->stable_value(0) == 150u);
        require(refusal([&] { mini.pause(40001); }) == "game " + mini_package.name + " does not allow pausing");
    }

    // Root commitment policy is platform configuration. The owner stays partitioned throughout,
    // so only the timeout fallback can commit; a watermark-only root must keep waiting.
    for (const bool timeout_fallback : {true, false}) {
        Flash flash;
        const auto policy_directory = directory / (timeout_fallback ? "fallback" : "watermark");
        auto services =
            bayou::file_root_services(policy_directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                         .total_arena_bytes = bayou::SessionGame::arena_bytes});
        if (!timeout_fallback)
            services.commitment = {.select = bayou::CommitPolicy::watermark};

        tet::Node root(flash.storage(), 11, "generic", 184, true, [] { return 7; }, tet::RootType::Full, services);
        root.library().put(bytes);
        const tet::Setup setup{
            .name = "policy", .revision = 1, .game = package.name, .entries = {{.mac = 22, .class_name = "game"}}};
        root.create_session(root.library().put(tet::encode(setup)), 0);
        root.poll(0);
        require(root.problem().empty());

        root.start(1);
        require(root.submit(2, {1}, 10) == bayou::Result::Applied);

        for (std::uint64_t now = 100; now <= 40'000; now += 100)
            root.poll(now);

        require(root.owner(2)->progress().committed == (timeout_fallback ? 1u : 0u));
    }

    {
        Flash flash;
        auto services =
            bayou::file_root_services(directory / "invalid", {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        services.commitment.select = nullptr;
        bool rejected = false;
        try {
            tet::Node root(flash.storage(), 11, "generic", 184, true, [] { return 7; }, tet::RootType::Full, services);
        } catch (const std::runtime_error&) {
            rejected = true;
        }

        require(rejected);
    }

    // The root is a laptop and the package has an adapter for `generic` only: the root replays logic alone and
    // still reaches the player's state.
    Flash root_flash, player_flash;
    std::uint64_t session_id = 0;
    {
        auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        tet::Node root(root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services);
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        const auto game = root.library().put(bytes);
        require(player.library().put(bytes) == game);
        const tet::Setup setup{
            .name = "combat", .revision = 1, .game = package.name, .entries = {{.mac = 22, .class_name = "game"}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        root.send = root.send_nearby = [&](const auto& packet) {
            require(packet.size() <= 184);
            if (!partition) {
                player.receive(11, packet, now);
                player.receive(11, packet, now);
            }
        };
        player.send = player.send_nearby = [&](const auto& packet) {
            require(packet.size() <= 184);
            if (!partition) {
                root.receive(22, packet, now);
                root.receive(22, packet, now);
            }
        };
        // Run-control dissemination is Trickle-timed; the root's own command push delivers the register.
        session_id = root.create_session(setup_id, 0);
        player.library().put(root.library().read(session_id));
        root.poll(0);
        player.poll(0);
        require(root.problem().empty() && player.problem().empty());
        require(player.render(0)->starts_with("paused "));
        root.start(1);
        require(!player.input("unmapped", 1));
        partition = true;
        require(root.submit(2, {1}, 10) == bayou::Result::Applied);
        require(player.input("kill", 20));
        require(player.render(0) == "100:0:0");
        partition = false;
        for (now = 100; now < 50000; now += 100) {
            root.poll(now);
            player.poll(now);
            if (now == 20000)
                require(root.owner(2)->progress().committed == 2);
        }

        require(player.render(0) == "0:0:1");
        require(root.owner(2)->view() == player.owner(2)->view());
        require(root.owner(2)->progress().committed == 2);
        require(player.owner(2)->progress().committed == 2);
        // Recycle the eight-record window repeatedly; root retains original records.
        for (unsigned round = 0; round < 20; ++round) {
            require(root.submit(2, {1}, now) == bayou::Result::Applied);
            const auto deadline = now + 35000;
            for (; now < deadline; now += 100) {
                root.poll(now);
                player.poll(now);
            }
        }

        require(root.owner(2)->progress().committed == 22);
        require(player.owner(2)->progress().committed == 22);
        require(root.owner(2)->view() == player.owner(2)->view());
        // Combat does not allow pausing; Device::pause stands in for the pause a root restart makes.
        partition = true;
        root.device().pause(now);
        // The disconnected player has not learned about the pause yet: in a game that cannot be paused, its event
        // counts.
        require(player.input("environment", now + 1));
        partition = false;
        const auto pause_deadline = now + 40000;
        for (; now < pause_deadline; now += 100) {
            root.poll(now);
            player.poll(now);
        }

        require(root.owner(2)->progress().committed == 23);
        require(player.owner(2)->progress().committed == 23);
        require(player.submit(2, {3}, now) == bayou::Result::Waiting);
        require(player.render(0)->starts_with("paused "));
        require(root.checkpoint() && player.checkpoint());
    }

    {
        auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        tet::Node root(root_flash.storage(), 11, "laptop", 184, true, [] { return 7; }, tet::RootType::Full, services);
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        root.poll(0);
        player.poll(0);
        require(root.problem().empty() && player.problem().empty());
        require(root.device().state().session == session_id);
        require(player.render(0) == "paused 0:0:1");
        require(root.owner(2)->view() == player.owner(2)->view());
        require(root.owner(2)->progress().committed == 23);
    }

    environment_is_shared(argv[1], directory);
    timers_follow_game_time(argv[1], directory);
    std::filesystem::remove_all(directory);
    std::cout << "runtime Node sessions, partition reconciliation and restart passed\n";
}
