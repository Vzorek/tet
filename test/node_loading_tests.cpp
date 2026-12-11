// Loading status, retry semantics, root setup validation, and restart or session switch power cuts through Node,
// with runtime packages. Residents are wired directly; node_loading_schwi_tests covers the radio network.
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
    std::vector<std::uint8_t> partial; ///< Class `player`, partial root.
    std::vector<std::uint8_t> combat; ///< Class `game`, full root.
    std::string partial_name;
    std::string combat_name;
};

constexpr std::uint64_t root_mac = 33, player_mac = 44, spare_mac = 55;

std::vector<std::uint8_t> command(std::uint64_t seq, std::uint64_t session, std::uint64_t run) {
    return tet::encode(
        tet::RegisterPacket{.state = {.seq = seq, .session = session, .run = run, .root = root_mac}, .time = 1000});
}

/// The members of a run: the player device, which declares the partial game's class 0, `player`.
std::vector<std::uint8_t> listing(std::uint64_t run) {
    return tet::encode(tet::MembersPacket{.run = static_cast<std::uint32_t>(run), .members = {{.id = player_mac}}});
}

tet::Setup lineup(const std::string& game, std::uint32_t revision, std::vector<tet::Setup::Row> rows) {
    return {.name = "lineup", .revision = revision, .game = game, .rows = std::move(rows)};
}

bool wants(const std::vector<std::vector<std::uint8_t>>& sent, std::uint64_t id) {
    for (const auto& packet : sent) {
        if (packet.size() >= 10 && packet[0] == tet::Replicator::want_magic &&
            tet::detail::Reader{.bytes = packet, .offset = 2}.get(8) == id)
            return true;
    }

    return false;
}

/// A resident that hears run control from a root that is not simulated, so tests can name any session.
struct Resident {
    Flash flash;
    std::unique_ptr<Node> node;
    std::vector<std::vector<std::uint8_t>> nearby;

    explicit Resident(std::uint64_t mac, std::string device_type = "generic", std::string class_name = "player") {
        node = std::make_unique<Node>(flash.storage(), mac, std::move(device_type), std::move(class_name),
                                      tet::bayou::link_datagram_bytes, false, [] { return 5; });
        node->send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            if (options.kind == bricks::disnet::mesh::Kind::Neighborhood)
                nearby.emplace_back(payload.begin(), payload.end());

            return bricks::disnet::mesh::SendResult::Queued;
        };
    }

    std::uint64_t put(std::span<const std::uint8_t> bytes) {
        return node->library().put(bytes);
    }

    /// @param listed Whether the run's members list the player device.
    void follow(std::uint64_t seq, std::uint64_t session, std::uint64_t run, std::uint64_t now = 0,
                bool listed = true) {
        node->receive(root_mac, command(seq, session, run), now);

        if (listed)
            node->receive(root_mac, listing(run), now);

        node->poll(now);
    }
};

void unassigned_devices_need_no_game(const Packages& packages) {
    Resident spare(spare_mac, "generic", "");
    const auto game = tet::object_id(packages.partial);
    const auto setup = spare.put(tet::encode(lineup(packages.partial_name, 1, {})));
    const auto session =
        spare.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
    spare.follow(1, session, 1);

    require(spare.node->status() == Status::Unassigned && spare.node->problem() == "unassigned",
            "a device that declares no class is unassigned as soon as it has the session and the setup");
    require(!spare.node->library().contains(game), "it does not wait for the game");
    require(!spare.node->render(0) && !spare.node->input("kill", 1) && spare.node->owner(2) == nullptr,
            "and runs no game code");

    spare.node->poll(400);
    require(wants(spare.nearby, game), "it still fetches the game, to serve its neighbours");

    const auto attempts = spare.node->_load_attempts;
    spare.put(packages.partial);
    spare.node->poll(800);
    require(spare.node->status() == Status::Unassigned && spare.node->_load_attempts == attempts,
            "the arriving game changes nothing");
}

void invalid_assignments_do_not_run(const Packages& packages) {
    const auto game = tet::object_id(packages.partial);
    const auto check = [&](const std::string& class_name, std::vector<tet::Setup::Value> values,
                           const std::string& device_type, const std::string& problem, bool linked) {
        Resident resident(player_mac, device_type, class_name);
        resident.put(packages.partial);
        const auto setup = resident.put(tet::encode(lineup(
            packages.partial_name, 1, {{.match = tet::Setup::Row::mac_match, .id = player_mac,
                                        .class_name = linked ? class_name : "", .values = values}})));
        const auto session =
            resident.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
        resident.follow(1, session, 1, 0, false);

        require(resident.node->status() == (linked ? Status::Invalid : Status::Unassigned),
                "a device that cannot join with the class it was given is invalid, with its own one it waits");
        require(resident.node->problem() == problem, "with the reason");
        require(resident.node->owner(2) == nullptr && !resident.node->render(0), "and instantiates no game");

        const auto attempts = resident.node->_load_attempts;
        resident.put(tet::encode(lineup(packages.partial_name, 2, {})));
        resident.node->poll(100);
        require(resident.node->_load_attempts == attempts, "it is not evaluated again in the same run");
    };

    // A class of another game is none here: the device waits for one.
    Resident ghost(player_mac, "generic", "ghost");
    ghost.put(packages.partial);
    const auto setup = ghost.put(tet::encode(lineup(packages.partial_name, 1, {})));
    ghost.follow(1, ghost.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac})), 1,
                 0, false);
    require(ghost.node->status() == Status::Unassigned, "a device with a class the game does not have is unassigned");

    // It says so within 4 seconds, and after 10, 20, 40 and from then on every 60 seconds, each up to 4 more.
    std::vector<std::uint64_t> said;
    std::uint64_t now = 0;
    ghost.node->send = [&](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
        const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
        if (options.kind != bricks::disnet::mesh::Kind::Neighborhood) {
            const auto frame = tet::JoinFrame::read(bytes);

            if (frame && frame->class_index == tet::JoinFrame::no_class && frame->type == "generic")
                said.push_back(now / 1000);
        }
        return bricks::disnet::mesh::SendResult::Queued;
    };

    for (; now <= 200'000; now += 100)
        ghost.node->poll(now);

    const std::vector<std::uint64_t> due{0, 10, 30, 70, 130, 190};
    require(said.size() >= 5 && said.size() <= 6 && said[0] < 5, "it says so ever less often");

    for (std::size_t i = 0; i < said.size(); ++i)
        require(said[i] >= due[i] && said[i] <= due[i] + 4 * (i + 1), "and not at the same time as others");

    for (const bool linked : {true, false}) {
        check("player", {}, "door", "class player has no device adapter for door", linked);
        check("player", {{.key = 9, .value = 1}}, "generic", "class player does not take setup key 9 from its row",
              linked);
    }
}

void missing_objects_are_retried(const Packages& packages) {
    Resident resident(player_mac);
    const auto game = tet::object_id(packages.partial);
    const auto setup_bytes =
        tet::encode(lineup(packages.partial_name, 1, {}));
    const auto session_bytes =
        tet::encode(tet::Session{.nonce = 1, .game = game, .setup = tet::object_id(setup_bytes), .root = root_mac});
    const auto session = tet::object_id(session_bytes);
    resident.follow(1, session, 1);
    require(resident.node->status() == Status::Waiting && resident.node->problem().starts_with("waiting for session "),
            "a missing session is awaited");

    const auto attempts = resident.node->_load_attempts;
    for (std::uint64_t now = 1; now < 10; ++now)
        resident.node->poll(now);

    require(resident.node->_load_attempts == attempts, "nothing is evaluated again until the library changes");

    resident.put(session_bytes);
    resident.node->poll(10);
    require(resident.node->problem().starts_with("waiting for setup "), "then the setup");

    resident.put(setup_bytes);
    resident.node->poll(20);
    require(resident.node->status() == Status::Waiting && resident.node->problem().starts_with("waiting for game "),
            "an assigned resident waits for its game");

    resident.put(packages.partial);
    resident.node->poll(30);
    require(resident.node->status() == Status::Loaded && resident.node->problem().empty() && resident.node->partial() &&
                resident.node->partial()->local(),
            "the part is played once the last object arrives");
}

/// A game with a partial root built before the partial-root runtime (execution ABI 1) does not play: it is the hard
/// error `Package`.
void legacy_partial_packages_are_refused(const Packages& packages) {
    Resident resident(player_mac);
    std::vector<std::pair<tet::Error, std::uint64_t>> told;
    resident.node->on_failure = [&](tet::Error error, std::uint64_t run, std::string_view) {
        told.push_back({error, run});
    };
    auto legacy = packages.partial;
    const auto abi = 1 + 2 + packages.partial_name.size() + 4 + 2;
    require(legacy[abi] == 2, "the partial-root package is built for the partial-root runtime");

    legacy[abi] = 1;
    legacy[abi - 2] = 4; // An ABI 1 package reconciles "always".
    require(tet::decode_package_index(legacy).execution != tet::PackageIndex::Execution::Partial, "an ABI 1 index");

    const auto setup_bytes =
        tet::encode(lineup(packages.partial_name, 1, {}));
    const auto session_bytes = tet::encode(
        tet::Session{.nonce = 1, .game = resident.put(legacy), .setup = resident.put(setup_bytes), .root = root_mac});
    resident.follow(1, resident.put(session_bytes), 1);
    require(resident.node->status() == Status::Failed && resident.node->error() == tet::Error::Package &&
                resident.node->problem() ==
                    "rebuild this game: games with a partial root run on the partial-root runtime",
            "an ABI 1 game with a partial root is refused");
    require(told.size() == 1 && told[0].first == tet::Error::Package && told[0].second == 1,
            "and the failure is told once, with its run, e.g. for the failure log");
}

void deterministic_failures_wait_for_another_run(const Packages& packages) {
    Resident resident(player_mac);
    const auto broken = tet::test::package_variant(
        packages.partial, {.name = packages.partial_name, .revision = 2, .code = "throw new Error('broken bundle');"});
    const auto broken_id = resident.put(broken);
    const auto setup =
        resident.put(tet::encode(lineup(packages.partial_name, 1, {})));
    const auto bad =
        resident.put(tet::encode(tet::Session{.nonce = 1, .game = broken_id, .setup = setup, .root = root_mac}));
    resident.follow(1, bad, 1);
    require(resident.node->status() == Status::Failed &&
                resident.node->problem().find("broken bundle") != std::string::npos,
            "a bundle that throws fails the load, with its error");

    const auto attempts = resident.node->_load_attempts;
    for (std::uint32_t revision = 2; revision < 6; ++revision) {
        resident.put(tet::encode(lineup(packages.partial_name, revision, {})));
        resident.node->poll(revision);
    }

    require(resident.node->_load_attempts == attempts && resident.node->status() == Status::Failed,
            "unrelated library activity does not evaluate the broken game again");

    const auto good = resident.put(packages.partial);
    const auto session =
        resident.put(tet::encode(tet::Session{.nonce = 2, .game = good, .setup = setup, .root = root_mac}));
    resident.follow(2, session, 2, 10);
    require(resident.node->status() == Status::Loaded && resident.node->problem().empty(),
            "a new run is evaluated again");
}

/**
 * A resident reads the package index and then only its class's logic and device adapter, never the whole package. A
 * 40 KiB device adapter for another device type therefore costs it no RAM while loading.
 */
void loading_reads_only_the_needed_code(const Packages& packages) {
    auto spec = tet::test::decode_spec(packages.partial);
    const auto plain = tet::test::encode_package(spec);
    spec.name += "-wide";
    spec.adapters.push_back({.class_index = 0, .device_type = "door", .code = std::string(40'000, 'x')});
    const auto wide = tet::test::encode_package(spec);

    const auto peak = [&](const std::vector<std::uint8_t>& bytes, const std::string& name) {
        Resident resident(player_mac);
        const auto game = resident.put(bytes);
        const auto setup = resident.put(tet::encode(lineup(name, 1, {})));
        const auto session =
            resident.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
        const auto before = heap::held;
        heap::reset();
        resident.follow(1, session, 1);
        require(resident.node->status() == Status::Loaded, "the resident loads its part");
        return heap::peak - before;
    };

    const auto plain_peak = peak(plain, packages.partial_name);
    const auto wide_peak = peak(wide, spec.name);
    std::cout << "peak heap while loading: " << plain_peak << " bytes for a " << plain.size() << "-byte package, "
              << wide_peak << " bytes for a " << wide.size() << "-byte package (host, " << sizeof(void*) * 8
              << "-bit; includes the " << bayou::SessionGame::arena_bytes << "-byte JS arena)\n";
    require(wide_peak < plain_peak + 2048, "code for another device type is never read");
    require(wide.size() > 40'000 && wide_peak < plain_peak + wide.size() / 4, "far less than the package");
}

void the_root_validates_setups(const Packages& packages) {
    Flash flash;
    Node root(flash.storage(), root_mac, "generic", "ghost", tet::bayou::link_datagram_bytes, true, [] { return 7; });
    const auto game = root.library().put(packages.partial);
    const auto items = root.library().items().size();
    const auto ghost = root.library().put(tet::encode(lineup(packages.partial_name, 1, {})));

    require(refusal([&] { root.create_session(ghost, 0); }) ==
                "invalid setup: device 000000000021: unknown class ghost",
            "a root declaring an unknown class is refused");
    require(refusal([&] {
                root.library().put(tet::encode(lineup(packages.partial_name, 3,
                                                      {{.match = tet::Setup::Row::mac_match, .id = player_mac},
                                                       {.match = tet::Setup::Row::mac_match, .id = player_mac}})));
            }) == "identifier listed twice in a setup",
            "a setup listing a device twice is never stored");
    require(root.library().items().size() == items + 1, "a refused setup creates no session");

    const auto stored =
        root.library().put(tet::encode(tet::Session{.nonce = 9, .game = game, .setup = ghost, .root = root_mac}));
    require(!refusal([&] { root.load_session(stored, 0); }).empty(), "loading a session it cannot play is refused");
    require(root.device().state().seq == 0, "run control is unchanged");
}

/// A root and one player device, connected directly. A device whose storage fails while receiving crashes.
struct Pair {
    Flash root_flash, player_flash;
    std::vector<std::uint8_t> game;
    std::string game_name;
    std::string class_name;
    bool full;
    std::filesystem::path archive;
    std::unique_ptr<Node> root, player;
    std::uint64_t now = 0;
    std::uint64_t booted = 0; ///< When the player device was: its clock counts from there.
    bool player_crashed = false;
    std::uint32_t revision = 0;

    Pair(const Packages& packages, bool full_root)
        : game(full_root ? packages.combat : packages.partial),
          game_name(full_root ? packages.combat_name : packages.partial_name),
          class_name(full_root ? "game" : "player"), full(full_root),
          archive(std::filesystem::temp_directory_path() /
                  ("tet-node-loading-" + std::to_string(::getpid()) + (full_root ? "-full" : "-partial"))) {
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
            root_flash.storage(), root_mac, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 7; },
            full ? tet::RootType::Full : tet::RootType::Partial, services);
        root->library().put(game);
        wire(*root, [this](const std::vector<std::uint8_t>& bytes) {
            deliver([&] { player->receive(root_mac, bytes, now - booted); });
        });
    }

    void boot_player() {
        player.reset();
        booted = now;
        player = std::make_unique<Node>(player_flash.storage(), player_mac, "generic", class_name,
                                        tet::bayou::link_datagram_bytes, false, [] { return 9; });
        wire(*player, [this](const std::vector<std::uint8_t>& bytes) {
            if (root)
                root->receive(player_mac, bytes, now);
        });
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
        const auto setup = root->library().put(tet::encode(lineup(game_name, ++revision, {})));
        return root->create_session(setup, now);
    }

    void run(std::uint64_t duration) {
        for (const auto end = now + duration; now < end; now += 100) {
            root->poll(now);
            deliver([&] { player->poll(now - booted); });
        }
    }

    /// Events the player device played in its run: its owner history's in a game with a full root, its local play's in
    /// a game with a partial root.
    std::uint32_t sent() const {
        return full ? player->owner(2)->progress().received[1] : player->partial()->local()->sequence() - 1;
    }

    /// One event of the player device's part: `discover` in the game with a partial root, a submitted payload in the
    /// full one.
    bool play(std::uint64_t at) {
        return full ? player->submit(2, {1}, at - booted) == bayou::Result::Applied
                    : player->input("discover", at - booted);
    }
};

void reloads_and_switches_keep_identities(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(15'000);
    require(pair.player->status() == Status::Loaded, "the player device fetched and loaded its part");

    const auto run = pair.player->device().state().run;
    pair.root->start(pair.now);
    for (unsigned i = 0; i < 3; ++i)
        require(pair.play(pair.now + i), "the player device plays");

    pair.run(1000);
    // Every game with a partial root may be paused, so the root reloads its running session.
    const auto session = pair.root->device().state().session;
    pair.root->load_session(session, pair.now);
    pair.run(1000);
    require(pair.player->device().state().run == run && !pair.player->device().active(),
            "reloading the loaded session keeps its run, paused");
    require(pair.sent() == 3, "and everything played in it");

    // A crash while storing the new register keeps the old run and its events.
    pair.player_flash.journal.readonly = true;
    pair.create();
    require(pair.player_crashed, "the player device crashed storing the register");
    pair.player_flash.journal.readonly = false;
    pair.boot_player();
    pair.player->poll(pair.now - pair.booted);
    require(pair.player->device().state().run == run && pair.sent() == 3, "nothing was released before the register");

    pair.run(4000);
    const auto second = pair.root->device().state().run;
    require(pair.player->device().state().run == second && pair.player->status() == Status::Loaded,
            "the restarted player device hears the new register and switches");
    require(!pair.player->device().active() && pair.sent() == 0, "the new session starts paused and empty");
    require(second != run, "every load of another session is a new run");
}

/// Power lost at each write of a run switch: the device keeps the previous run with its events, or has the new one,
/// empty; never a mix, and never the previous command.
void power_cuts_during_a_run_switch(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(15'000);
    unsigned kept = 0, switched = 0;

    for (int cut = 0; cut < 16; ++cut) {
        pair.root->start(pair.now);
        pair.run(500);
        require(pair.player->status() == Status::Loaded && pair.player->device().active(), "the player device plays");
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
            pair.player->poll(pair.now - pair.booted);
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
        require(pair.player->device().state() == pair.root->device().state(),
                "then the player device follows the root");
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
            require(pair.play(pair.now), "the player device plays");

        pair.run(35'000);
    }

    require(pair.root->owner(2)->progress().committed == 9, "the root committed every event");

    const auto sent = pair.sent();
    pair.boot_player();
    pair.run(200);
    require(pair.sent() == sent, "the restarted player device recovers its sequence past compaction");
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

/**
 * A device joins a run already under way, under either kind of root: the root lists it in the register and takes its
 * events. After a reboot it is listed already and does not join again; a join with a class the game lacks is not listed.
 */
void devices_join_mid_run(const Packages& packages, bool full) {
    Pair pair(packages, full);
    pair.player.reset();
    pair.create();
    pair.root->start(pair.now);
    pair.run(2000);
    require(pair.root->device().state().members.empty(), "the run goes on without members");

    pair.boot_player();
    pair.run(15'000);
    const auto& control = pair.root->device().state();
    require(control.members.size() == 1 && control.members[0].id == player_mac &&
                pair.player->status() == Status::Loaded && pair.player->device().active(),
            "the device joined the running run and loads its part");
    require(pair.play(pair.now) && pair.sent() == 1, "and plays");

    pair.run(full ? 40'000 : 2000);
    require(!full || pair.root->owner(2)->progress().committed == 1, "the root commits its event");

    const auto seq = control.seq;
    pair.boot_player();
    pair.run(5000);
    require(control.seq == seq && control.members.size() == 1 && pair.player->status() == Status::Loaded &&
                pair.sent() == 1,
            "a rebooted device is listed already: it does not join again");

    pair.class_name = "ghost";
    pair.boot_player();
    pair.run(5000);
    require(pair.player->status() == Status::Loaded && pair.play(pair.now) && pair.sent() == 2,
            "a listed device whose declared class changed keeps playing the class it is listed with");

    pair.root->receive(
        spare_mac, tet::JoinFrame{.run = static_cast<std::uint32_t>(control.run), .id = spare_mac, .class_index = 7}.encode(),
        pair.now);
    require(control.seq == seq && control.members.size() == 1, "a join with a class the game lacks is not listed");
}

/// A device the root does not list goes on asking, after a minute only now and then, says that it waits for the root, and
/// joins once the root answers.
void unanswered_joins_go_on(const Packages& packages) {
    Resident spare(spare_mac);
    std::vector<std::uint64_t> joins;
    std::uint64_t now = 0;
    spare.node->send = [&](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
        const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
        [[maybe_unused]] const std::uint8_t ttl =
            options.kind == bricks::disnet::mesh::Kind::Neighborhood ? 1 : options.ttl;
        if (options.kind != bricks::disnet::mesh::Kind::Neighborhood) {
            if (bytes[0] == tet::JoinFrame::tag) {
                joins.push_back(now);
                require(ttl >= 10, "heard far away");
            }
        }
        return bricks::disnet::mesh::SendResult::Queued;
    };
    const auto game = spare.put(packages.partial);
    const auto setup = spare.put(tet::encode(lineup(packages.partial_name, 1, {})));
    const auto session =
        spare.put(tet::encode(tet::Session{.nonce = 1, .game = game, .setup = setup, .root = root_mac}));
    spare.follow(1, session, 1);
    require(spare.node->status() == Status::Waiting && spare.node->problem() == "joining", "the device joins");

    for (; now <= 60'000; now += 100)
        spare.node->poll(now);

    require(joins.size() >= 25 && joins.size() <= 30, "every 2 seconds for a minute");

    for (; now <= 1'800'000; now += 100)
        spare.node->poll(now);

    require(joins.size() >= 48 && joins.size() <= 59, "then at most once a minute");
    require(spare.node->status() == Status::Waiting && spare.node->problem() == "waiting for the root" &&
                !spare.node->error(),
            "which is no error");

    spare.node->receive(
        root_mac, tet::encode(tet::MembersPacket{.run = 1, .members = {{.id = player_mac}, {.id = spare_mac}}}), now);
    spare.node->poll(now);
    require(spare.node->status() == Status::Loaded && spare.node->problem().empty(), "it plays once it is listed");
}

/// A device of the run goes on without the root, also after it restarts.
void members_play_without_the_root(const Packages& packages, bool full) {
    Pair pair(packages, full);
    pair.create();
    pair.run(15'000);
    pair.root->start(pair.now);
    pair.run(1000);
    require(pair.play(pair.now), "the device plays");

    pair.root.reset();

    for (const bool restarted : {false, true}) {
        if (restarted)
            pair.boot_player();

        for (const auto end = pair.now + 300'000; pair.now < end; pair.now += 100)
            pair.player->poll(pair.now - pair.booted);

        require(pair.player->status() == Status::Loaded && pair.player->problem().empty() && !pair.player->error(),
                "five minutes without the root stop nothing");
        require(pair.play(pair.now), "and it plays on");
    }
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

    const auto boot = [&] {
        Node(flash.storage(), player_mac, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 1; });
    };
    require(refusal(boot) == "unsupported run-control journal; clear legacy storage explicitly",
            "legacy storage is refused, not wiped");

    std::uint64_t game = 0;
    {
        // The library is independent of run control.
        tet::Library library(&flash.first, &flash.second);
        game = library.put(packages.partial);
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
        Node node(flash.storage(), player_mac, "generic", "player", tet::bayou::link_datagram_bytes, false,
                  [] { return 1; });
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
    const Packages packages{.partial = tet::test::read_package(argv[1], "partial"),
                            .combat = tet::test::read_package(argv[1], "combat"),
                            .partial_name = tet::decode_package_index(tet::test::read_package(argv[1], "partial")).name,
                            .combat_name = tet::decode_package_index(tet::test::read_package(argv[1], "combat")).name};

    unassigned_devices_need_no_game(packages);
    invalid_assignments_do_not_run(packages);
    missing_objects_are_retried(packages);
    legacy_partial_packages_are_refused(packages);
    deterministic_failures_wait_for_another_run(packages);
    the_root_validates_setups(packages);
    loading_reads_only_the_needed_code(packages);
    reloads_and_switches_keep_identities(packages);
    power_cuts_during_a_run_switch(packages);
    restarts_never_reuse_event_identities(packages);
    devices_join_mid_run(packages, false);
    devices_join_mid_run(packages, true);
    unanswered_joins_go_on(packages);
    members_play_without_the_root(packages, false);
    members_play_without_the_root(packages, true);
    legacy_control_storage_is_cleared_explicitly(packages);
    std::cout << "Node loading, retry, validation and restart tests passed\n";
}
