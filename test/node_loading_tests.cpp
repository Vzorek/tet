// Loading status, retry semantics, root setup validation, and restart or session switch power cuts through Node,
// with runtime packages. Boards are wired directly; node_loading_schwi_tests covers the radio network.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/runtime_packages.hpp"

#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <source_location>
#include <string>
#include <unistd.h>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using tet::Node;
using Status = tet::Node::Status;

void require(bool ok, const char* message, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

/// The message of the exception that an action throws, or empty.
std::string refusal(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::runtime_error& error) {
        return error.what();
    }

    return {};
}

struct Flash {
    esp_partition_t control{8 * 4096}, journal{8 * 4096}, first{32 * 4096}, second{32 * 4096};

    Node::Storage storage() {
        return {.control = &control, .journal = &journal, .first_library = &first, .second_library = &second};
    }
};

struct Packages {
    std::vector<std::uint8_t> mini;   ///< Class `player`, mini root.
    std::vector<std::uint8_t> combat; ///< Class `game`, full root.
    std::string mini_name;
    std::string combat_name;
};

constexpr std::uint64_t root_mac = 33, player_mac = 44, spare_mac = 55;

std::vector<std::uint8_t> command(std::uint64_t seq, std::uint64_t session, std::uint64_t run) {
    return tet::encode(
        tet::RegisterPacket{.state = {.seq = seq, .session = session, .run = run, .root = root_mac}, .time = 1000});
}

tet::Setup lineup(const std::string& game, std::uint32_t revision, std::vector<tet::Setup::Entry> entries) {
    return {.name = "lineup", .revision = revision, .game = game, .entries = std::move(entries)};
}

bool wants(const std::vector<std::vector<std::uint8_t>>& sent, std::uint64_t id) {
    for (const auto& packet : sent) {
        if (packet.size() >= 10 && packet[0] == tet::Replicator::want_magic &&
            tet::detail::Reader{.bytes = packet, .offset = 2}.get(8) == id)
            return true;
    }

    return false;
}

/// A board that hears run control from a root that is not simulated, so tests can name any session.
struct Board {
    Flash flash;
    std::unique_ptr<Node> node;
    std::vector<std::vector<std::uint8_t>> nearby;

    explicit Board(std::uint64_t mac, std::string hardware = "generic") {
        node = std::make_unique<Node>(flash.storage(), mac, std::move(hardware), 184, false, [] { return 5; });
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { nearby.push_back(bytes); };
    }

    std::uint64_t put(std::span<const std::uint8_t> bytes) {
        return node->library().put(bytes);
    }

    void follow(std::uint64_t seq, std::uint64_t session, std::uint64_t run, std::uint64_t now = 0) {
        node->receive(root_mac, command(seq, session, run), now);
        node->poll(now);
    }
};

void unassigned_boards_need_no_game(const Packages& packages) {
    Board spare(spare_mac);
    const auto game = tet::object_id(packages.mini);
    const auto setup = spare.put(
        tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player", .choices = {}}})));
    const auto session =
        spare.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
    spare.follow(1, session, 1);

    require(spare.node->status() == Status::Unassigned && spare.node->problem() == "unassigned",
            "a board without an entry is unassigned as soon as it has the session and the setup");
    require(!spare.node->library().contains(game), "it does not wait for the game");
    require(!spare.node->render() && !spare.node->input("kill", 1) && spare.node->owner(2) == nullptr,
            "and runs no game code");

    spare.node->poll(400);
    require(wants(spare.nearby, game), "it still fetches the game, to serve its neighbours");

    const auto attempts = spare.node->_load_attempts;
    spare.put(packages.mini);
    spare.node->poll(800);
    require(spare.node->status() == Status::Unassigned && spare.node->_load_attempts == attempts,
            "the arriving game changes nothing");
}

void invalid_assignments_do_not_run(const Packages& packages) {
    const auto game = tet::object_id(packages.mini);
    const auto check = [&](tet::Setup::Entry entry, const std::string& hardware, bool with_game,
                           const std::string& problem) {
        Board board(player_mac, hardware);
        if (with_game)
            board.put(packages.mini);

        const auto setup = board.put(tet::encode(lineup(packages.mini_name, 1, {std::move(entry)})));
        const auto session =
            board.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
        board.follow(1, session, 1);

        require(board.node->status() == Status::Invalid, "an unusable entry is invalid");
        require(board.node->problem() == problem, "with the reason");
        require(board.node->owner(2) == nullptr && !board.node->render(), "and instantiates no game");

        const auto attempts = board.node->_load_attempts;
        board.put(tet::encode(lineup(packages.mini_name, 2, {})));
        board.node->poll(100);
        require(board.node->_load_attempts == attempts, "an invalid entry is not evaluated again in the same run");
    };

    check({.mac = player_mac, .class_name = "ghost", .choices = {}}, "generic", true, "unknown class ghost");
    check({.mac = player_mac, .class_name = "player", .choices = {}}, "door", true,
          "class player has no adapter for door");
    check({.mac = player_mac, .class_name = "player", .choices = {{"team", "red"}}}, "generic", false,
          "legacy string choices; runtime setups use numeric values");
}

void missing_objects_are_retried(const Packages& packages) {
    Board board(player_mac);
    const auto game = tet::object_id(packages.mini);
    const auto setup_bytes =
        tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player", .choices = {}}}));
    const auto session_bytes =
        tet::encode(tet::Session{.nonce = 1, .game = game, .setup = tet::object_id(setup_bytes), .root = root_mac});
    const auto session = tet::object_id(session_bytes);
    board.follow(1, session, 1);
    require(board.node->status() == Status::Waiting && board.node->problem().starts_with("waiting for session "),
            "a missing session is awaited");

    const auto attempts = board.node->_load_attempts;
    for (std::uint64_t now = 1; now < 10; ++now)
        board.node->poll(now);

    require(board.node->_load_attempts == attempts, "nothing is evaluated again until the library changes");

    board.put(session_bytes);
    board.node->poll(10);
    require(board.node->problem().starts_with("waiting for setup "), "then the setup");

    board.put(setup_bytes);
    board.node->poll(20);
    require(board.node->status() == Status::Waiting && board.node->problem().starts_with("waiting for game "),
            "an assigned board waits for its game");

    board.put(packages.mini);
    board.node->poll(30);
    require(board.node->status() == Status::Loaded && board.node->problem().empty() && board.node->owner(2),
            "the part is played once the last object arrives");
}

void deterministic_failures_wait_for_another_run(const Packages& packages) {
    Board board(player_mac);
    const auto broken = tet::test::package_variant(
        packages.mini, {.name = packages.mini_name, .revision = 2, .code = "throw new Error('broken bundle');"});
    const auto broken_id = board.put(broken);
    const auto setup = board.put(
        tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player", .choices = {}}})));
    const auto bad =
        board.put(tet::encode(tet::Session{.nonce = 1, .game = broken_id, .setup = setup, .root = root_mac}));
    board.follow(1, bad, 1);
    require(board.node->status() == Status::Failed && board.node->problem().find("broken bundle") != std::string::npos,
            "a bundle that throws fails the load, with its error");

    const auto attempts = board.node->_load_attempts;
    for (std::uint32_t revision = 2; revision < 6; ++revision) {
        board.put(tet::encode(lineup(packages.mini_name, revision, {})));
        board.node->poll(revision);
    }

    require(board.node->_load_attempts == attempts && board.node->status() == Status::Failed,
            "unrelated library activity does not evaluate the broken game again");

    const auto good = board.put(packages.mini);
    const auto session =
        board.put(tet::encode(tet::Session{.nonce = 2, .game = good, .setup = setup, .root = root_mac}));
    board.follow(2, session, 2, 10);
    require(board.node->status() == Status::Loaded && board.node->problem().empty(), "a new run is evaluated again");
}

void the_root_validates_setups(const Packages& packages) {
    Flash flash;
    Node root(flash.storage(), root_mac, "generic", 184, true, [] { return 7; });
    const auto game = root.library().put(packages.mini);
    const auto items = root.library().items().size();
    const auto ghost = root.library().put(
        tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "ghost", .choices = {}}})));
    const auto legacy = root.library().put(tet::encode(
        lineup(packages.mini_name, 2, {{.mac = player_mac, .class_name = "player", .choices = {{"team", "red"}}}})));

    require(refusal([&] { root.create_session(ghost, 0); }) == "setup assigns unknown class ghost",
            "an unknown class is refused");
    require(refusal([&] { root.create_session(legacy, 0); }) ==
                "setup has legacy string choices; runtime setups use numeric values",
            "legacy choices are refused");
    require(refusal([&] {
                root.library().put(tet::encode(lineup(packages.mini_name, 3,
                                                      {{.mac = player_mac, .class_name = "player", .choices = {}},
                                                       {.mac = player_mac, .class_name = "player", .choices = {}}})));
            }) == "device listed twice in a setup",
            "a setup listing a device twice is never stored");
    require(root.library().items().size() == items + 2, "a refused setup creates no session");

    const auto stored =
        root.library().put(tet::encode(tet::Session{.nonce = 9, .game = game, .setup = ghost, .root = root_mac}));
    require(!refusal([&] { root.load_session(stored, 0); }).empty(), "loading a session with a bad setup is refused");
    require(!refusal([&] { root.device().load_session(stored, 1, 0); }).empty(), "also through Device");
    require(root.device().state().seq == 0, "run control is unchanged");
}

/// A root and one player, connected directly. A board whose storage fails while receiving crashes.
struct Pair {
    Flash root_flash, player_flash;
    std::vector<std::uint8_t> game;
    std::string game_name;
    std::string class_name;
    bool full;
    std::filesystem::path archive;
    std::unique_ptr<Node> root, player;
    std::uint64_t now = 0;
    bool player_crashed = false;
    std::uint32_t revision = 0;

    Pair(const Packages& packages, bool full_root)
        : game(full_root ? packages.combat : packages.mini),
          game_name(full_root ? packages.combat_name : packages.mini_name), class_name(full_root ? "game" : "player"),
          full(full_root),
          archive(std::filesystem::temp_directory_path() /
                  ("tet-node-loading-" + std::to_string(::getpid()) + (full_root ? "-full" : "-mini"))) {
        std::filesystem::remove_all(archive);
        boot_root();
        boot_player();
    }

    ~Pair() {
        player.reset();
        root.reset();
        std::filesystem::remove_all(archive);
    }

    void boot_root() {
        root.reset();
        Node::RootServices services;
        if (full)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = bayou::SessionGame::arena_bytes});

        root = std::make_unique<Node>(
            root_flash.storage(), root_mac, "generic", 184, true, [] { return 7; },
            full ? tet::RootType::Full : tet::RootType::Mini, services);
        root->library().put(game);
        root->send = root->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            deliver([&] { player->receive(root_mac, bytes, now); });
        };
    }

    void boot_player() {
        player.reset();
        player = std::make_unique<Node>(player_flash.storage(), player_mac, "generic", 184, false, [] { return 9; });
        player->send = player->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (root)
                root->receive(player_mac, bytes, now);
        };
        player_crashed = false;
    }

    void deliver(const std::function<void()>& receive) {
        if (!player || player_crashed)
            return;

        try {
            receive();
        } catch (const std::exception&) {
            player_crashed = true;
        }
    }

    /// A new setup revision and a session of it, created and loaded by the root.
    std::uint64_t create() {
        const auto setup = root->library().put(
            tet::encode(lineup(game_name, ++revision, {{.mac = player_mac, .class_name = class_name, .choices = {}}})));
        return root->create_session(setup, now);
    }

    void run(std::uint64_t duration) {
        for (const auto end = now + duration; now < end; now += 100) {
            root->poll(now);
            deliver([&] { player->poll(now); });
        }
    }

    std::uint32_t sent() const {
        return player->owner(2)->progress().received[1];
    }
};

void reloads_and_switches_keep_identities(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(5000);
    require(pair.player->status() == Status::Loaded, "the player fetched and loaded its part");

    const auto run = pair.player->device().state().run;
    pair.root->start(pair.now);
    for (unsigned i = 0; i < 3; ++i)
        require(pair.player->submit(2, {1}, pair.now + i) == bayou::Result::Applied, "the player plays");

    pair.run(1000);
    pair.root->load_session(pair.root->device().state().session, pair.now);
    pair.run(1000);
    require(pair.player->device().state().run == run && !pair.player->device().active(),
            "reloading the loaded session keeps its run, paused");
    require(pair.sent() == 3, "and everything played in it");

    // A crash while storing the new register keeps the old run and its events.
    pair.player_flash.control.readonly = true;
    pair.create();
    require(pair.player_crashed, "the player crashed storing the register");
    pair.player_flash.control.readonly = false;
    pair.boot_player();
    pair.player->poll(pair.now);
    require(pair.player->device().state().run == run && pair.sent() == 3, "nothing was erased before the register");

    // A crash after the register was stored, while erasing the journal.
    pair.player_flash.journal.readonly = true;
    pair.create();
    pair.run(3000);
    const auto second = pair.root->device().state().run;
    require(pair.player->device().state().run == second && pair.player->status() == Status::Failed,
            "the journal could not be erased");
    pair.player_flash.journal.readonly = false;
    pair.boot_player();
    pair.run(1000);
    require(pair.player->device().state().run == second && pair.player->status() == Status::Loaded,
            "the restarted player finishes the switch");
    require(!pair.player->device().active() && pair.sent() == 0, "the new session starts paused and empty");

    // A crash after the journal was erased, while binding it to the new run.
    pair.root->start(pair.now);
    pair.run(200);
    require(pair.player->submit(2, {1}, pair.now) == bayou::Result::Applied && pair.sent() == 1, "it plays");
    pair.create();
    pair.player_flash.control.readonly = true;
    pair.run(3000);
    const auto third = pair.root->device().state().run;
    require(pair.player->status() == Status::Failed, "the binding could not be stored");
    pair.player_flash.control.readonly = false;
    pair.boot_player();
    pair.run(1000);
    require(pair.player->device().state().run == third && pair.player->status() == Status::Loaded && pair.sent() == 0,
            "the restarted player erases again and binds the new run");
    require(third != second && second != run, "every load of another session is a new run");
}

void restarts_never_reuse_event_identities(const Packages& packages) {
    Pair pair(packages, true);
    pair.create();
    pair.run(2000);
    require(pair.root->status() == Status::Loaded && pair.player->status() == Status::Loaded, "both load");

    pair.root->start(pair.now);
    pair.run(200);
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < 3; ++i)
            require(pair.player->submit(2, {1}, pair.now) == bayou::Result::Applied, "the player plays");

        pair.run(35'000);
    }

    require(pair.root->owner(2)->progress().committed == 9, "the root committed every event");

    const auto sent = pair.sent();
    pair.boot_player();
    pair.run(200);
    require(pair.sent() == sent, "the restarted player recovers its sequence past compaction");
    require(pair.player->submit(2, {1}, pair.now) == bayou::Result::Applied && pair.sent() == sent + 1,
            "its next event takes the next sequence number");

    pair.boot_root();
    pair.boot_player();
    pair.run(3000);
    pair.root->start(pair.now);
    pair.run(200);
    require(pair.player->submit(2, {1}, pair.now) == bayou::Result::Applied && pair.sent() == sent + 2,
            "also after everything restarted");

    pair.run(40'000);
    require(pair.root->owner(2)->progress().committed == 11, "the root commits both: neither identity was reused");
    require(pair.root->owner(2)->view() == pair.player->owner(2)->view(), "and both agree");
}

void legacy_control_storage_is_cleared_explicitly(const Packages& packages) {
    Flash flash;
    {
        auto legacy = bricks::chronicler::Chronicler::create(&flash.control, 1, false);
        const std::vector<std::uint8_t> record{'R', 1, 2, 3, 4, 5, 6, 7, 8};
        legacy.push(record, true);
    }

    const auto boot = [&] { Node(flash.storage(), player_mac, "generic", 184, false, [] { return 1; }); };
    require(refusal(boot) == "unsupported run-control journal; clear legacy storage explicitly",
            "legacy storage is refused, not wiped");

    std::uint64_t game = 0;
    {
        // The library is independent of run control.
        tet::Library library(&flash.first, &flash.second);
        game = library.put(packages.mini);
    }

    require(refusal([&] { Node::clear_legacy_run_control(flash.storage(), true); }) ==
                "a root's run control is never cleared: new runs could reuse its run ids",
            "a root keeps its run counter");

    flash.control.readonly = true;
    require(!refusal([&] { Node::clear_legacy_run_control(flash.storage(), false); }).empty(), "a failed clear throws");
    require(!refusal(boot).empty(), "and an interrupted clear still refuses to boot");

    flash.control.readonly = false;
    Node::clear_legacy_run_control(flash.storage(), false);
    {
        Node node(flash.storage(), player_mac, "generic", 184, false, [] { return 1; });
        require(node.device().state().seq == 0 && node.status() == Status::Idle, "cleared storage boots blank");
        require(node.library().contains(game), "the library is kept");
        node.receive(root_mac, command(4, 99, 4), 0);
    }

    require(refusal([&] { Node::clear_legacy_run_control(flash.storage(), false); }) ==
                "run-control storage is current; refusing to clear it",
            "current storage is never cleared, as that could reuse event identities");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_loading_tests <bayou_js directory>");
    const Packages packages{.mini = tet::test::read_package(argv[1], "mini"),
                            .combat = tet::test::read_package(argv[1], "combat"),
                            .mini_name = tet::decode_package(tet::test::read_package(argv[1], "mini")).name,
                            .combat_name = tet::decode_package(tet::test::read_package(argv[1], "combat")).name};

    unassigned_boards_need_no_game(packages);
    invalid_assignments_do_not_run(packages);
    missing_objects_are_retried(packages);
    deterministic_failures_wait_for_another_run(packages);
    the_root_validates_setups(packages);
    reloads_and_switches_keep_identities(packages);
    restarts_never_reuse_event_identities(packages);
    legacy_control_storage_is_cleared_explicitly(packages);
    std::cout << "Node loading, retry, validation and restart tests passed\n";
}
