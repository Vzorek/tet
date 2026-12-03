// Loading status, retry semantics, root setup validation, and restart or session switch power cuts through Node,
// with runtime packages. Boards are wired directly; node_loading_schwi_tests covers the radio network.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <source_location>
#include <string>
#include <unistd.h>

// Heap accounting for the ranged-loading measurement: bytes held now, and the most held since the last reset.
namespace heap {

std::size_t held = 0;
std::size_t peak = 0;

void reset() {
    peak = held;
}

} // namespace heap

void* operator new(std::size_t size) {
    auto* block = static_cast<std::size_t*>(std::malloc(size + sizeof(std::max_align_t)));

    if (!block)
        throw std::bad_alloc();

    *block = size;
    heap::held += size;
    heap::peak = std::max(heap::peak, heap::held);
    return reinterpret_cast<char*>(block) + sizeof(std::max_align_t);
}

void operator delete(void* pointer) noexcept {
    if (!pointer)
        return;

    auto* block = reinterpret_cast<std::size_t*>(static_cast<char*>(pointer) - sizeof(std::max_align_t));
    heap::held -= *block;
    std::free(block);
}

void* operator new[](std::size_t size) {
    return operator new(size);
}

void operator delete[](void* pointer) noexcept {
    operator delete(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using tet::test::Node;
using Status = tet::test::Node::Status;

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
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};

    Node::Storage storage() {
        return {.journal = &journal, .first_library = &first, .second_library = &second};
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
    const auto setup =
        spare.put(tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player"}})));
    const auto session =
        spare.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
    spare.follow(1, session, 1);

    require(spare.node->status() == Status::Unassigned && spare.node->problem() == "unassigned",
            "a board without an entry is unassigned as soon as it has the session and the setup");
    require(!spare.node->library().contains(game), "it does not wait for the game");
    require(!spare.node->render(0) && !spare.node->input("kill", 1) && spare.node->owner(2) == nullptr,
            "and runs no game code");

    spare.node->poll(400);
    require(wants(spare.nearby, game), "it still fetches the game, to serve its neighbours");

    const auto attempts = spare.node->_load_attempts;
    spare.put(packages.mini);
    spare.node->poll(800);
    require(spare.node->status() == Status::Unassigned && spare.node->_load_attempts == attempts,
            "the arriving game changes nothing");
}

/// A version 2 setup, as saved before setup keys: one entry with a string choice.
std::vector<std::uint8_t> legacy_setup(const std::string& game) {
    std::vector<std::uint8_t> out{'S', 2};
    tet::detail::put_string(out, "lineup", 2);
    tet::detail::put(out, 1, 4);
    tet::detail::put_string(out, game, 2);
    tet::detail::put_count(out, 1);
    tet::detail::put(out, player_mac, 8);
    tet::detail::put_string(out, "player", 2);
    tet::detail::put_count(out, 1);
    tet::detail::put_string(out, "team", 2);
    tet::detail::put_string(out, "red", 2);
    tet::detail::put_count(out, 0);
    tet::detail::put_count(out, 0);
    return out;
}

void invalid_assignments_do_not_run(const Packages& packages) {
    const auto game = tet::object_id(packages.mini);
    const auto check = [&](const std::vector<std::uint8_t>& setup_bytes, const std::string& hardware,
                           const std::string& problem) {
        Board board(player_mac, hardware);
        board.put(packages.mini);
        const auto setup = board.put(setup_bytes);
        const auto session =
            board.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
        board.follow(1, session, 1);

        require(board.node->status() == Status::Invalid, "an unusable entry is invalid");
        require(board.node->problem() == problem, "with the reason");
        require(board.node->owner(2) == nullptr && !board.node->render(0), "and instantiates no game");

        const auto attempts = board.node->_load_attempts;
        board.put(tet::encode(lineup(packages.mini_name, 2, {})));
        board.node->poll(100);
        require(board.node->_load_attempts == attempts, "an invalid entry is not evaluated again in the same run");
    };
    const auto entry = [&](const std::string& class_name, std::vector<tet::Setup::Value> values = {}) {
        return tet::encode(
            lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = class_name, .values = values}}));
    };

    check(entry("ghost"), "generic", "unknown class ghost");
    check(entry("player"), "door", "class player has no adapter for door");
    check(entry("player", {{.key = 9, .value = 1}}), "generic", "class player does not use setup key 9");
    check(legacy_setup(packages.mini_name), "generic", "re-save setup: version 2 setups predate numeric setup keys");
}

void missing_objects_are_retried(const Packages& packages) {
    Board board(player_mac);
    const auto game = tet::object_id(packages.mini);
    const auto setup_bytes = tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player"}}));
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
    require(board.node->status() == Status::Loaded && board.node->problem().empty() && board.node->mini() &&
            board.node->mini()->local(),
            "the part is played once the last object arrives");
}

/// A mini game built before the mini runtime (execution ABI 1) does not play: it is the hard error `Package`.
void legacy_mini_packages_are_refused(const Packages& packages) {
    Board board(player_mac);
    std::vector<std::pair<tet::Error, std::uint64_t>> told;
    board.node->on_failure = [&](tet::Error error, std::uint64_t run, std::string_view) {
        told.push_back({error, run});
    };
    auto legacy = packages.mini;
    const auto abi = 2 + 2 + packages.mini_name.size() + 4 + 2;
    require(legacy[abi] == 2, "the mini package is built for the mini runtime");

    legacy[abi] = 1;
    require(tet::decode_package_index(legacy).execution != tet::Package::Execution::Mini, "an ABI 1 index");

    const auto setup_bytes = tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player"}}));
    const auto session_bytes = tet::encode(tet::Session{
        .nonce = 1, .game = board.put(legacy), .setup = board.put(setup_bytes), .root = root_mac});
    board.follow(1, board.put(session_bytes), 1);
    require(board.node->status() == Status::Failed && board.node->error() == tet::Error::Package &&
                board.node->problem() == "rebuild this game: mini games run on the mini runtime",
            "an ABI 1 mini game is refused");
    require(told.size() == 1 && told[0].first == tet::Error::Package && told[0].second == 1,
            "and the failure is told once, with its run, e.g. for the failure log");
}

void deterministic_failures_wait_for_another_run(const Packages& packages) {
    Board board(player_mac);
    const auto broken = tet::test::package_variant(
        packages.mini, {.name = packages.mini_name, .revision = 2, .code = "throw new Error('broken bundle');"});
    const auto broken_id = board.put(broken);
    const auto setup =
        board.put(tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "player"}})));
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

/// A version 3 package still decodes from the cache, but no session plays it.
void superseded_packages_must_be_rebuilt(const Packages& packages) {
    const auto old = tet::test::encode_version3(tet::test::decode_spec(packages.mini));
    const auto name = tet::decode_package(old).name;
    const std::string rebuild = "rebuild this game: package version 3 is no longer playable";

    Board board(player_mac);
    const auto game = board.put(old);
    const auto setup = board.put(tet::encode(lineup(name, 1, {{.mac = player_mac, .class_name = "player"}})));
    const auto session =
        board.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
    board.follow(1, session, 1);
    require(board.node->status() == Status::Failed && board.node->problem() == rebuild, "a board refuses it");

    Flash flash;
    Node root(flash.storage(), root_mac, "generic", 184, true, [] { return 7; });
    root.library().put(old);
    const auto root_setup =
        root.library().put(tet::encode(lineup(name, 1, {{.mac = player_mac, .class_name = "player"}})));
    require(!root.can_host(game), "the root does not offer it");
    require(refusal([&] { root.create_session(root_setup, 0); }) == rebuild, "and creates no session of it");
}

/**
 * A board reads the package index and then only its class's logic and adapter, never the whole package. A 40 KiB
 * adapter for other hardware therefore costs it no RAM while loading.
 */
void loading_reads_only_the_needed_code(const Packages& packages) {
    auto spec = tet::test::decode_spec(packages.mini);
    const auto plain = tet::test::encode_package(spec);
    spec.name += "-wide";
    spec.adapters.push_back({.class_index = 0, .hardware = "door", .code = std::string(40'000, 'x')});
    const auto wide = tet::test::encode_package(spec);

    const auto peak = [&](const std::vector<std::uint8_t>& bytes, const std::string& name) {
        Board board(player_mac);
        const auto game = board.put(bytes);
        const auto setup = board.put(tet::encode(lineup(name, 1, {{.mac = player_mac, .class_name = "player"}})));
        const auto session =
            board.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
        const auto before = heap::held;
        heap::reset();
        board.follow(1, session, 1);
        require(board.node->status() == Status::Loaded, "the board loads its part");
        return heap::peak - before;
    };

    const auto plain_peak = peak(plain, packages.mini_name);
    const auto wide_peak = peak(wide, spec.name);
    std::cout << "peak heap while loading: " << plain_peak << " bytes for a " << plain.size() << "-byte package, "
              << wide_peak << " bytes for a " << wide.size() << "-byte package (host, " << sizeof(void*) * 8
              << "-bit; includes the " << bayou::SessionGame::arena_bytes << "-byte JS arena)\n";
    require(wide_peak < plain_peak + 2048, "code for other hardware is never read");
    require(wide.size() > 40'000 && wide_peak < plain_peak + wide.size() / 4, "far less than the package");
}

void the_root_validates_setups(const Packages& packages) {
    Flash flash;
    Node root(flash.storage(), root_mac, "generic", 184, true, [] { return 7; });
    const auto game = root.library().put(packages.mini);
    const auto items = root.library().items().size();
    const auto ghost =
        root.library().put(tet::encode(lineup(packages.mini_name, 1, {{.mac = player_mac, .class_name = "ghost"}})));
    const auto legacy = root.library().put(legacy_setup(packages.mini_name));

    require(refusal([&] { root.create_session(ghost, 0); }) ==
                "invalid setup: device 00000000002c: unknown class ghost",
            "an unknown class is refused");
    require(refusal([&] { root.create_session(legacy, 0); }) ==
                "invalid setup: re-save setup: version 2 setups predate numeric setup keys",
            "a setup saved before setup keys is refused");
    require(refusal([&] {
                root.library().put(tet::encode(lineup(
                    packages.mini_name, 3,
                    {{.mac = player_mac, .class_name = "player"}, {.mac = player_mac, .class_name = "player"}})));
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
            tet::encode(lineup(game_name, ++revision, {{.mac = player_mac, .class_name = class_name}})));
        return root->create_session(setup, now);
    }

    void run(std::uint64_t duration) {
        for (const auto end = now + duration; now < end; now += 100) {
            root->poll(now);
            deliver([&] { player->poll(now); });
        }
    }

    /// Events the player played in its run: its owner history's in a full game, its local play's in a mini game.
    std::uint32_t sent() const {
        return full ? player->owner(2)->progress().received[1] : player->mini()->local()->sequence() - 1;
    }

    /// One event of the player's part: `discover` in the mini game, a submitted payload in the full one.
    bool play(std::uint64_t at) {
        return full ? player->submit(2, {1}, at) == bayou::Result::Applied : player->input("discover", at);
    }
};

void reloads_and_switches_keep_identities(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(15'000);
    require(pair.player->status() == Status::Loaded, "the player fetched and loaded its part");

    const auto run = pair.player->device().state().run;
    pair.root->start(pair.now);
    for (unsigned i = 0; i < 3; ++i)
        require(pair.play(pair.now + i), "the player plays");

    pair.run(1000);
    // Every mini game may be paused, so the root reloads its running session.
    const auto session = pair.root->device().state().session;
    pair.root->load_session(session, pair.now);
    pair.run(1000);
    require(pair.player->device().state().run == run && !pair.player->device().active(),
            "reloading the loaded session keeps its run, paused");
    require(pair.sent() == 3, "and everything played in it");

    // A crash while storing the new register keeps the old run and its events.
    pair.player_flash.journal.readonly = true;
    pair.create();
    require(pair.player_crashed, "the player crashed storing the register");
    pair.player_flash.journal.readonly = false;
    pair.boot_player();
    pair.player->poll(pair.now);
    require(pair.player->device().state().run == run && pair.sent() == 3, "nothing was released before the register");

    pair.run(4000);
    const auto second = pair.root->device().state().run;
    require(pair.player->device().state().run == second && pair.player->status() == Status::Loaded,
            "the restarted player hears the new register and switches");
    require(!pair.player->device().active() && pair.sent() == 0, "the new session starts paused and empty");
    require(second != run, "every load of another session is a new run");
}

/// Power lost at each write of a run switch: the board keeps the previous run with its events, or has the new one,
/// empty; never a mix, and never the previous command.
void power_cuts_during_a_run_switch(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(15'000);
    unsigned kept = 0, switched = 0;

    for (int cut = 0; cut < 16; ++cut) {
        pair.root->start(pair.now);
        pair.run(500);
        require(pair.player->status() == Status::Loaded && pair.player->device().active(), "the player plays");
        require(pair.play(pair.now), "an event of the current run");
        const auto before = pair.player->device().state();
        const auto sent = pair.sent();

        pair.player_flash.journal.writes_until_failure = cut;
        pair.create();
        pair.player_flash.journal.writes_until_failure = -1;

        if (!pair.player_crashed) {
            require(cut > 0 && pair.player->device().state() == pair.root->device().state(),
                    "enough writes complete the switch");
            ++switched;
        } else {
            pair.boot_player();
            pair.player->poll(pair.now);
            const auto& after = pair.player->device().state();

            if (after.run == before.run) {
                require(after == before && pair.sent() == sent, "the previous run in force, with its events");
                ++kept;
            } else {
                require(after == pair.root->device().state() && pair.sent() == 0, "or the new run, empty");
                ++switched;
            }
        }

        pair.run(4000);
        require(pair.player->device().state() == pair.root->device().state(), "then the player follows the root");
    }

    require(kept > 0 && switched > 0, "both outcomes occur across the cuts");
    std::cout << "run switch cut at 16 write positions: previous run kept " << kept << ", new run " << switched << '\n';
}

void restarts_never_reuse_event_identities(const Packages& packages) {
    Pair pair(packages, true);
    pair.create();
    pair.run(15'000);
    require(pair.root->status() == Status::Loaded && pair.player->status() == Status::Loaded, "both load");

    pair.root->start(pair.now);
    pair.run(200);
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < 3; ++i)
            require(pair.play(pair.now), "the player plays");

        pair.run(35'000);
    }

    require(pair.root->owner(2)->progress().committed == 9, "the root committed every event");

    const auto sent = pair.sent();
    pair.boot_player();
    pair.run(200);
    require(pair.sent() == sent, "the restarted player recovers its sequence past compaction");
    require(pair.play(pair.now) && pair.sent() == sent + 1,
            "its next event takes the next sequence number");

    pair.boot_root();
    pair.boot_player();
    pair.run(3000);
    pair.root->start(pair.now);
    pair.run(200);
    require(pair.play(pair.now) && pair.sent() == sent + 2,
            "also after everything restarted");

    pair.run(40'000);
    require(pair.root->owner(2)->progress().committed == 11, "the root commits both: neither identity was reused");
    require(pair.root->owner(2)->view() == pair.player->owner(2)->view(), "and both agree");
}

void legacy_control_storage_is_cleared_explicitly(const Packages& packages) {
    Flash flash;
    {
        // Older firmware's run-control partition, `tet_control`, at the start of what is now `tet_journal`.
        esp_partition_t control{8 * 4096};
        auto legacy = bricks::chronicler::Chronicler::create(&control, 1, false);
        std::vector<std::uint8_t> record;
        tet::detail::put(record, 0x32435942, 4);
        tet::detail::put(record, 1000, 8);
        tet::detail::put(record, 4, 8);
        const auto encoded = tet::encode(tet::Register{.seq = 4, .session = 99, .run = 4, .root = root_mac});
        record.insert(record.end(), encoded.begin(), encoded.end());
        record.push_back(0);
        legacy.push(record, true);
        std::copy(control.bytes.begin(), control.bytes.end(), flash.journal.bytes.begin());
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

    flash.journal.readonly = true;
    require(!refusal([&] { Node::clear_legacy_run_control(flash.storage(), false); }).empty(), "a failed clear throws");
    require(!refusal(boot).empty(), "and an interrupted clear still refuses to boot");

    flash.journal.readonly = false;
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
                            .mini_name = tet::decode_package_index(tet::test::read_package(argv[1], "mini")).name,
                            .combat_name = tet::decode_package_index(tet::test::read_package(argv[1], "combat")).name};

    unassigned_boards_need_no_game(packages);
    invalid_assignments_do_not_run(packages);
    missing_objects_are_retried(packages);
    legacy_mini_packages_are_refused(packages);
    deterministic_failures_wait_for_another_run(packages);
    the_root_validates_setups(packages);
    superseded_packages_must_be_rebuilt(packages);
    loading_reads_only_the_needed_code(packages);
    reloads_and_switches_keep_identities(packages);
    power_cuts_during_a_run_switch(packages);
    restarts_never_reuse_event_identities(packages);
    legacy_control_storage_is_cleared_explicitly(packages);
    std::cout << "Node loading, retry, validation and restart tests passed\n";
}
