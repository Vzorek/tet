#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "support/payloads.hpp"
#include "support/recording_hardware.hpp"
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

/// Value `index` of owner `id`'s history on `node`, read by its class's layout (tet/docs/state-layout.md#packing).
std::uint32_t owner_value(const tet::test::Node& node, std::uint32_t id, std::size_t index) {
    return node.owner_game(id)->value(node.owner(id)->view(), index);
}

// The scoped example's stable setup keys: fnv1a32("tet.setup:" + name) | 0x80000000.
constexpr std::uint32_t team_key = 0xdd0e9ae0, season_key = 0xf568ac3c;

struct Flash {
    esp_partition_t journal{16 * 4096}, a{32 * 4096}, b{32 * 4096};
    tet::test::Node::Storage storage() {
        return {&journal, &a, &b};
    }
};

/// A traffic class that always has one frame of its own tag, and consumes frames carrying that tag.
class TaggedTraffic final : public tet::TrafficClass {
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
 * Further traffic classes share the router's one-packet-per-second budget in round-robin order, also in a partial root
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

void environment_is_shared(const std::string& packages, const std::filesystem::path& directory) {
    const auto bytes = tet::test::scoped_package(
        packages, {.code = 131074, .kind = tet::PackageIndex::InitKind::Random, .a = 1000, .b = 2000});
    const auto name = tet::decode_package_index(bytes).name;
    Flash root_flash, red_flash, blue_flash;
    // One loaded engine replays the players; the root's own part has another.
    auto services = bayou::file_root_services(directory / "environment",
                                              {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                               .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});
    tet::test::Node root(
        root_flash.storage(), 11, "laptop", "root", tet::bayou::link_datagram_bytes, true, [] { return 0x0123456789abcdefull; }, tet::RootType::Full,
        services);
    tet::test::Node red(red_flash.storage(), 22, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 9; });
    tet::test::Node blue(blue_flash.storage(), 33, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 10; });
    const tet::Setup setup{
        .name = "environment",
        .revision = 1,
        .game = name,
        .rows = {{.match = tet::Setup::Row::mac_match, .id = 11, .values = {{.key = season_key, .value = 5}}},
                 {.match = tet::Setup::Row::mac_match, .id = 22, .values = {{.key = team_key, .value = 0}}},
                 {.match = tet::Setup::Row::mac_match, .id = 33, .values = {{.key = team_key, .value = 1}}}}};
    const auto setup_id = root.library().put(tet::encode(setup));
    root.library().put(bytes);

    require(root.check_setup(setup_id).empty());

    auto wrong = setup;
    wrong.name = "wrong";
    wrong.rows[0].values.clear();
    std::string refused;
    try {
        root.create_session(root.library().put(tet::encode(wrong)), 0);
    } catch (const std::runtime_error& error) {
        refused = error.what();
    }

    require(refused == "invalid setup: device 00000000000b: class root requires setup key season");
    require(root.device().state().seq == 0);

    std::uint64_t now = 0;
    wire(root, [&](const auto& packet) {
        red.receive(11, packet, now);
        blue.receive(11, packet, now);
    });
    wire(red, [&](const auto& packet) { root.receive(22, packet, now); });
    wire(blue, [&](const auto& packet) { root.receive(33, packet, now); });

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
    require(root.status() == tet::test::Node::Status::Loaded && red.status() == tet::test::Node::Status::Loaded);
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
    require(owner_value(root, 2, 1) == 100);
}

/**
 * Game time through Node. The renderer sees it stand still during a pause. A player device that has not heard of a
 * pause keeps counting, records that game time with its event, and the root keeps the result after reconciliation.
 * Timers fire at the recorded game time, and restart reproduces every recorded time.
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
        tet::test::Node root(
            root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services());
        tet::test::Node player(player_flash.storage(), 22, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 9; });
        const tet::Setup setup{
            .name = "timers", .revision = 1, .game = name, .rows = {{.match = tet::Setup::Row::mac_match, .id = 22}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        root.library().put(bytes);
        player.library().put(bytes);
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        wire(root, [&](const auto& packet) {
            if (!partition)
                player.receive(11, packet, now);
        });
        wire(player, [&](const auto& packet) {
            if (!partition)
                root.receive(22, packet, now);
        });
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
        require(!player.input("open", 10'999) && owner_value(player, 2, 0) == 0);

        // Cut off, the player device has not heard of the root's pause and keeps counting. The timers game does not
        // allow pausing; Device::pause stands in for the pause a root restart makes, which every game has.
        partition = true;
        root.device().pause(6000);
        require(player.render(12'000) == "t=11000 now=12000 presses=1 since=1001 opened=0 score=0");
        require(player.input("open", 12'000) && owner_value(player, 2, 0) == 1);
        recorded_open = player.owner(2)->operation(opened)->payload;
        require(recorded_open == tet::test::event_payload<bayou::SessionGame::Payload>(1, {{11'000}}));

        // Reconciliation keeps the result: the root replays the recorded time, not its own timeline.
        partition = false;
        now = 12'000;
        run(50'000);
        require(owner_value(root, 2, 0) == 1 && root.owner(2)->progress().committed == 1);
        require(root.owner(2)->operation(opened)->payload == *recorded_open);

        // Having heard of the pause, the player device's game time stands still until the root starts again.
        require(player.render(now) == "paused t=5000 now=50000 presses=2 since=38000 opened=1 score=0");
        root.start(now);
        const auto resumed = now;
        require(player.render(resumed + 1000) == "t=6000 now=51000 presses=2 since=39000 opened=1 score=0");

        // The score timer fires at one minute of recorded game time and not a millisecond earlier.
        require(!player.input("score", resumed + 54'999));
        require(player.input("score", resumed + 55'000));
        recorded_score = player.owner(2)->operation(scored)->payload;
        require(recorded_score == tet::test::event_payload<bayou::SessionGame::Payload>(2, {{3, 1}, {60'000}}));
        run(resumed + 100'000);
        require(root.owner(2)->view() == player.owner(2)->view() && owner_value(root, 2, 1) == 3);
        require(root.owner(2)->progress().committed == 2 && player.owner(2)->progress().committed == 2);
    }

    // Restart: both recover the recorded times from storage, with the same results.
    tet::test::Node root(root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services());
    tet::test::Node player(player_flash.storage(), 22, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 9; });
    root.poll(0);
    player.poll(0);
    require(root.problem().empty() && player.problem().empty());
    require(root.owner(2)->view() == player.owner(2)->view() && owner_value(player, 2, 1) == 3);
    require(root.owner(2)->operation(opened)->payload == *recorded_open);
    require(root.owner(2)->operation(scored)->payload == *recorded_score);
}

// The schedule example: events by sorted name, fields by sorted name with the due times after them.
constexpr std::uint32_t press = 1, ring = 2, start = 3, tick = 5;
constexpr std::size_t presses = 1, rings = 2, ticks = 3, ring_due = 4, tick_due = 5;

/// A full root (MAC 33) with file archives and one device (MAC 44) playing the player, wired both ways unless
/// `partition` is set.
struct RootField {
    RootField(const std::vector<std::uint8_t>& package, const std::filesystem::path& archive)
        : bytes(package),
          partial(
              root_flash.storage(), 33, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 12; }, tet::RootType::Full,
              bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                  .total_arena_bytes = bayou::SessionGame::arena_bytes})) {
        const auto setup_id =
            partial.library().put(tet::encode(tet::Setup{.name = "schedule",
                                                         .revision = 1,
                                                         .game = tet::decode_package_index(bytes).name,
                                                         .rows = {{.match = tet::Setup::Row::mac_match, .id = 44}}}));
        partial.library().put(bytes);
        session = partial.library().read(partial.create_session(setup_id, 0));
        setup = partial.library().read(setup_id);
        wire(partial, [this](const auto& packet) {
            if (!partition && player)
                player->receive(33, packet, local());
        });
        boot(true);
    }

    /// The device's own clock, which starts at 0 when it boots.
    std::uint64_t local() const {
        return now - booted;
    }

    /// A device restart keeps its flash and loses everything else, its clock included.
    void boot(bool first = false) {
        booted = now;
        player.reset();
        player = std::make_unique<tet::test::Node>(player_flash.storage(), 44, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 13; });
        wire(*player, [this](const auto& packet) {
            if (!partition)
                partial.receive(44, packet, now);
        });

        if (first) {
            player->library().put(bytes);
            player->library().put(setup);
            player->library().put(session);
        }
    }

    /// Polls both devices every 100 ms, noting the most operations one poll of the player executed.
    void run(std::uint64_t until) {
        for (; now < until; now += 100) {
            partial.poll(now);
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

    std::uint32_t value(std::size_t index) const {
        return owner_value(*player, 2, index);
    }

    std::vector<std::uint8_t> bytes, session, setup;
    Flash root_flash, player_flash;
    tet::test::Node partial;
    std::unique_ptr<tet::test::Node> player;
    std::uint64_t now = 0;
    std::uint64_t booted = 0;
    bool partition = false;
    std::uint64_t worst_poll = 0;
};

/**
 * Scheduled events through Node, in a full-root session. A press rings 30 s of
 * game time later, exactly then: the device submits the ring itself when its game time gets there. A started tick
 * repeats every 10 s, three times, and stops. The pending times are replicated state, so a device restarted between
 * ticks recovers them and fires on time, with the same state.
 */
void schedule_through_node(const std::string& packages, const std::filesystem::path& directory) {
    RootField field(tet::test::read_package(packages, "schedule"), directory / "schedule");
    field.run(1000);
    field.partial.start(field.now);
    field.run(3000);
    require(field.player->status() == tet::test::Node::Status::Loaded && field.player->problem().empty());

    // Game time on both devices is the local clock less 1000 ms; the press records 2000 and rings at 32,000.
    require(field.player->input("press", field.now));
    require(field.value(ring_due) == 32'000);
    field.run(32'999);
    field.player->poll(32'999);
    require(field.value(rings) == 0);
    field.player->poll(33'000);
    require(field.value(rings) == 1 && field.value(ring_due) == 0);
    const auto* rang = field.history().operation({.origin = 1, .sequence = 2});
    require(rang && rang->payload == tet::test::event_payload<bayou::SessionGame::Payload>(ring, {{32'000}}));

    // A periodic flow: three ticks, 10 s apart, from game time 34,000.
    field.now = 33'000;
    field.run(35'000);
    require(field.player->input("start", field.now) && field.value(tick_due) == 44'000);
    field.run(45'100);
    require(field.value(ticks) == 1 && field.value(tick_due) == 54'000);

    // Restarted between ticks, the device recovers the pending time and fires on time.
    const auto before = field.history().view();
    field.boot();
    field.player->poll(field.local());
    require(field.history().view() == before);
    field.run(54'900);
    require(field.value(ticks) == 1);
    field.run(55'100);
    require(field.value(ticks) == 2);
    field.run(66'000);
    require(field.value(ticks) == 3 && field.value(tick_due) == 74'000);

    // No ticks are left, so the due tick fails its guard; the device submits nothing more.
    const auto made = field.history().progress().received[1];
    field.run(130'000);
    require(field.value(ticks) == 3 && field.history().progress().received[1] == made);
    require(field.history().progress().committed == made);

    // The stuck tick does not hold up a later event: a press still rings, 30 s on. The tick goes on once a start lets it.
    const auto pressed = field.now - 1000;
    require(field.input("press") && field.value(ring_due) == pressed + 30'000);
    field.run(field.now + 30'000);
    field.player->poll(field.local());
    require(field.value(rings) == 2 && field.value(ring_due) == 0 && field.value(ticks) == 3);
    require(field.input("start"));
    field.run(field.now + 10'200);
    require(field.value(ticks) == 4);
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
void unpausable_session_refuses_pause(const std::string& packages, const std::filesystem::path& directory) {
    const auto bytes = tet::test::read_package(packages, "schedule");
    const auto name = tet::decode_package_index(bytes).name;
    require(!tet::decode_package_index(bytes).allow_pause);
    RootField field(bytes, directory / "unpausable");
    field.run(1000);
    require(refusal([&] { field.partial.pause(field.now); }) == "game " + name + " does not allow pausing");
    field.partial.start(field.now);
    field.run(3000);
    require(field.player->input("press", field.now));
    // The code and mark bytes and the recorded game time; no creation time after it.
    const auto& pressed = field.history().operation({.origin = 1, .sequence = 1})->payload;
    require(std::all_of(pressed.begin() + 6, pressed.end(), [](std::uint8_t byte) { return byte == 0; }));

    const auto session = field.partial.device().state().session;
    require(refusal([&] { field.partial.pause(field.now); }) == "game " + name + " does not allow pausing");
    require(refusal([&] { field.partial.load_session(session, field.now); }) ==
            "game " + name + " does not allow pausing");
    field.run(5000);
    require(field.partial.device().state().timeline.running() && field.player->device().active());
}

/**
 * Events a partitioned device made while the root had paused the run of a pausable game, under a full root: the root
 * commits them as skipped, and the device's history agrees. The device's game time goes back when it hears of the
 * pause, and a later event records the lower time. An event the root submits into the device's history records the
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
        tet::test::Node root(
            root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services());
        tet::test::Node player(player_flash.storage(), 22, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 9; });
        const tet::Setup setup{
            .name = "paused", .revision = 1, .game = name, .rows = {{.match = tet::Setup::Row::mac_match, .id = 22}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        root.library().put(bytes);
        player.library().put(bytes);
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        wire(root, [&](const auto& packet) {
            if (!partition)
                player.receive(11, packet, now);
        });
        wire(player, [&](const auto& packet) {
            if (!partition)
                root.receive(22, packet, now);
        });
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

        // Cut off, the player device does not hear that the root pauses at 5000, and presses again at 8000.
        partition = true;
        root.pause(5000);
        require(player.render(8000) == "t=7000 presses=1 rings=0 ticks=0 left=0");
        require(player.input("press", 8000) && owner_value(player, 2, presses) == 2);
        const auto unheard = player.owner(2)->operation(during_pause)->payload;
        require(bayou::load_value(unheard, {.offset = 2, .width = 4}) == 7000 &&
                bayou::load_value(unheard, {.offset = 6, .width = 4}) == 8001);

        partition = false;
        now = 8000;
        run(50'000);
        const auto& history = *root.owner(2);
        require(history.progress().committed == 2 && player.owner(2)->progress().committed == 2);
        require(history.discarded(during_pause) && !history.discarded(before_pause));
        require(player.owner(2)->discarded(during_pause));
        require(owner_value(root, 2, presses) == 1 && player.owner(2)->view() == history.view());

        // Having heard of the pause, the player device's game time went back from 7000 to 4000, and stays there.
        require(player.render(now) == "paused t=4000 presses=1 rings=0 ticks=0 left=0");
        root.start(now);
        run(now + 2000);
        require(player.input("press", now));
        require(bayou::load_value(player.owner(2)->operation(after_pause)->payload, {.offset = 2, .width = 4}) == 6000);

        // The root submits into the player's history with its own game time, 6100 a poll later.
        require(root.submit(2, {press}, now) == bayou::Result::Applied);
        require(bayou::load_value(root.owner(2)->operation(by_root)->payload, {.offset = 2, .width = 4}) ==
                root.device().game_time(now));
        run(now + 20'000);
        require(root.owner(2)->progress().committed == 4 && player.owner(2)->view() == root.owner(2)->view());
        require(owner_value(root, 2, presses) == 3);
        final = root.owner(2)->view();
    }

    // Both recover the same state from storage, skipped events still skipped.
    tet::test::Node root(root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services());
    tet::test::Node player(player_flash.storage(), 22, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 9; });
    root.poll(0);
    player.poll(0);
    require(root.problem().empty() && player.problem().empty());
    require(root.owner(2)->view() == final && player.owner(2)->view() == final);
}

int main(int argc, char** argv) {
    require(argc == 2);
    router_shares_budget_with_traffic();
    const auto bytes = tet::test::read_package(argv[1], "combat");
    const auto package = tet::decode_package_index(bytes);
    require(!package.allow_pause);
    const auto directory = std::filesystem::temp_directory_path() / ("tet-node-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    schedule_through_node(argv[1], directory);
    unpausable_session_refuses_pause(argv[1], directory);
    paused_events_under_full_root(argv[1], directory);

    {
        // A partial root hosts games with a partial root only.
        Flash flash;
        tet::test::Node partial(flash.storage(), 33, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 12; });
        require(!partial.can_host(partial.library().put(bytes)));
        require(partial.can_host(partial.library().put(tet::test::read_package(argv[1], "partial"))));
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

        tet::test::Node root(flash.storage(), 11, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services);
        root.library().put(bytes);
        const tet::Setup setup{.name = "policy",
                               .revision = 1,
                               .game = package.name,
                               .rows = {{.match = tet::Setup::Row::mac_match, .id = 22}}};
        root.create_session(root.library().put(tet::encode(setup)), 0);
        root.receive(22,
                     tet::JoinFrame{.run = static_cast<std::uint32_t>(root.device().state().run),
                                    .id = 22,
                                    .class_index = static_cast<std::uint8_t>(*package.find_class("game"))}
                         .encode(),
                     0);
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
            tet::test::Node root(flash.storage(), 11, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services);
        } catch (const std::runtime_error&) {
            rejected = true;
        }

        require(rejected);
    }

    // The root is a laptop and the package has a device adapter for `generic` only: the root replays logic alone and
    // still reaches the player's state.
    Flash root_flash, player_flash;
    std::uint64_t session_id = 0;
    {
        auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        tet::test::Node root(root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services);
        tet::test::Node player(player_flash.storage(), 22, "generic", "game", tet::bayou::link_datagram_bytes, false, [] { return 9; });
        const auto game = root.library().put(bytes);
        require(player.library().put(bytes) == game);
        const tet::Setup setup{.name = "combat",
                               .revision = 1,
                               .game = package.name,
                               .rows = {{.match = tet::Setup::Row::mac_match, .id = 22}}};
        const auto setup_id = root.library().put(tet::encode(setup));
        player.library().put(tet::encode(setup));
        std::uint64_t now = 0;
        bool partition = false;
        wire(root, [&](const auto& packet) {
            require(packet.size() <= tet::bayou::link_datagram_bytes);
            if (!partition) {
                player.receive(11, packet, now);
                player.receive(11, packet, now);
            }
        });
        wire(player, [&](const auto& packet) {
            require(packet.size() <= tet::bayou::link_datagram_bytes);
            if (!partition) {
                root.receive(22, packet, now);
                root.receive(22, packet, now);
            }
        });
        // Run-control dissemination is Trickle-timed; the root's own command push delivers the register.
        session_id = root.create_session(setup_id, 0);
        player.library().put(root.library().read(session_id));

        // The player joins, and the root's register lists it; the root's airtime recovers from those commands.
        for (now = 0; now < 1000; now += 100) {
            root.poll(now);
            player.poll(now);
        }

        require(root.problem().empty() && player.problem().empty());
        require(player.render(now)->starts_with("paused "));
        root.start(now);
        require(!player.input("unmapped", now));
        partition = true;
        require(root.submit(2, {1}, 1010) == bayou::Result::Applied);
        require(player.input("kill", 1020));
        require(player.render(0) == "100:0:0");
        partition = false;
        for (now = 1100; now < 50000; now += 100) {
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
        tet::test::Node root(root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; }, tet::RootType::Full, services);
        tet::test::Node player(player_flash.storage(), 22, "generic", "game", tet::bayou::link_datagram_bytes, false, [] { return 9; });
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
