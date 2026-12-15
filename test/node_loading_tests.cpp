// Loading status, retry semantics, root setup validation, and restart or session switch power cuts through Node,
// with runtime packages: the `partial` game under a partial root and the `timers` game under a full root, both played
// in a `PartialSession` and started at once, without waiting for the root. Residents are wired directly;
// node_loading_schwi_tests covers the radio network.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include "bricks/tet/root_role.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <source_location>
#include <string>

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
    esp_partition_t journal{16 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};

    Node::Storage storage() {
        return {.journal = &journal, .library = &library_files};
    }
};

struct Packages {
    std::vector<std::uint8_t> partial; ///< Class `player`, partial root.
    std::vector<std::uint8_t> full; ///< Class `player`, full root: timers.
    std::string partial_name;
    std::string full_name;
};

constexpr std::uint64_t root_mac = 33, player_mac = 44, spare_mac = 55;

/// The root's register of session `session` of `game` with setup 1.
std::vector<std::uint8_t> command(std::uint64_t seq, std::uint32_t session, std::uint64_t game) {
    return tet::encode(tet::RegisterPacket{
        .state = {.seq = seq, .session = session, .root = root_mac, .game = game, .setup = 1}, .time = 1000});
}

/// The root's answer to the player device, which declares the partial game's class 0, `player`.
std::vector<std::uint8_t> listing(std::uint32_t session) {
    return tet::LinkFrame{.session = session,
                          .what = tet::LinkFrame::What::Joined,
                          .joined = {{.id = player_mac, .owner = 2}}}
        .encode();
}

tet::Setup lineup(const std::string& game, std::uint16_t number, std::vector<tet::Setup::Row> rows) {
    return {.number = number, .name = "lineup", .game = game, .rows = std::move(rows)};
}

bool wants(const std::vector<std::vector<std::uint8_t>>& sent, std::uint64_t id) {
    for (const auto& packet : sent) {
        if (packet.size() >= 10 && packet[0] == tet::Replicator::want_magic &&
            tet::detail::Reader{.bytes = packet, .offset = 2}.get(8) == id)
            return true;
    }

    return false;
}

/// A resident that hears session control from a root that is not simulated, so tests can name any session.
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

    /// @param listed Whether the root answers the player device.
    void follow(std::uint64_t seq, std::uint32_t session, std::uint64_t game, std::uint64_t now = 0,
                bool listed = true) {
        node->receive(root_mac, command(seq, session, game), now);

        if (listed)
            node->receive(root_mac, listing(session), now);

        node->poll(now);
    }
};

void unassigned_devices_need_no_game(const Packages& packages) {
    Resident spare(spare_mac, "generic", "");
    const auto game = tet::object_id(packages.partial);
    const auto setup = spare.put(tet::encode(lineup(packages.partial_name, 1, {})));
    spare.follow(1, 1, game);

    require(spare.node->status() == Status::Unassigned && spare.node->problem() == "unassigned",
            "a device that declares no class is unassigned as soon as it has the session and the setup");
    require(!spare.node->library().contains(game), "it does not wait for the game");
    require(!spare.node->render(0) && !spare.node->input("kill", 1) && (!spare.node->partial() || !spare.node->partial()->local()),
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
        resident.follow(1, 1, game, 0, false);

        require(resident.node->status() == (linked ? Status::Invalid : Status::Unassigned),
                "a device that cannot join with the class it was given is invalid, with its own one it waits");
        require(resident.node->problem() == problem, "with the reason");
        require((!resident.node->partial() || !resident.node->partial()->local()) &&
                    !resident.node->render(0), "and instantiates no game");

        const auto attempts = resident.node->_load_attempts;
        resident.put(tet::encode(lineup(packages.partial_name, 2, {})));
        resident.node->poll(100);
        require(resident.node->_load_attempts == attempts, "it is not evaluated again in the same session");
    };

    // A class of another game is none here: the device waits for one.
    Resident ghost(player_mac, "generic", "ghost");
    ghost.put(packages.partial);
    const auto setup = ghost.put(tet::encode(lineup(packages.partial_name, 1, {})));
    ghost.follow(1, 1, game, 0, false);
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
    resident.follow(1, 1, game);
    require(resident.node->status() == Status::Waiting && resident.node->problem() == "waiting for setup 1",
            "a missing setup is awaited");

    const auto attempts = resident.node->_load_attempts;
    for (std::uint64_t now = 1; now < 10; ++now)
        resident.node->poll(now);

    require(resident.node->_load_attempts == attempts, "nothing is evaluated again until the library changes");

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

/// A game built for another format version than this firmware's is never stored: the library refuses it with what to
/// do, older or newer, so a device of a session of it waits for the game, without an error. Its own version is stored.
void packages_of_another_format_are_refused(const Packages& packages) {
    Resident resident(player_mac);
    const auto at = 1; // The version follows the package's magic.
    require(packages.partial[at] == (tet::format_version & 0xff) && packages.partial[at + 1] == tet::format_version >> 8,
            "the package is built for this firmware's format version");

    const auto version = [&](std::uint16_t number) {
        auto out = packages.partial;
        out[at] = static_cast<std::uint8_t>(number);
        out[at + 1] = static_cast<std::uint8_t>(number >> 8);
        return out;
    };
    const auto current = std::to_string(tet::format_version);
    const auto older = version(tet::format_version - 1);
    const auto newer = version(tet::format_version + 1);
    const auto said = "this game needs Tet format " + std::to_string(tet::format_version - 1) +
                      "; this device has format " + current + ": rebuild it with this Tet";
    const auto told = "this game needs Tet format " + std::to_string(tet::format_version + 1) +
                      "; this device has format " + current + ": reflash this device with a newer Tet";
    require(refusal([&] { tet::decode_package_index(older); }) == said, "an older game is refused: rebuild it");
    require(refusal([&] { resident.put(older); }) == said, "and so is storing it");
    require(refusal([&] { tet::decode_package_index(newer); }) == told, "a newer game is refused: reflash");
    require(refusal([&] { resident.put(newer); }) == told, "and so is storing it");

    for (const auto& refused : {older, newer})
        require(!resident.node->library().contains(tet::object_id(refused)), "neither is in the library");

    const auto game = tet::object_id(newer);
    resident.put(tet::encode(lineup(packages.partial_name, 1, {})));
    resident.follow(1, 1, game);
    require(resident.node->status() == Status::Waiting && resident.node->problem().starts_with("waiting for game ") &&
                !resident.node->error(),
            "a device of a session of it waits for the game");

    Resident other(player_mac);
    other.put(version(tet::format_version));
    require(other.node->library().contains(tet::object_id(packages.partial)), "the game of this version is stored");

    // A root of another firmware: its register is not taken, the device keeps its session and warns what to reflash.
    const auto session = other.node->device().state().session;
    auto foreign = command(2, 2, tet::object_id(packages.partial));
    foreign[1] = static_cast<std::uint8_t>(tet::format_version + 1);
    foreign[2] = static_cast<std::uint8_t>((tet::format_version + 1) >> 8);
    other.node->receive(root_mac, foreign, 0);
    require(other.node->device().state().session == session &&
                other.node->warning() == "the root's session needs Tet format " +
                                             std::to_string(tet::format_version + 1) + "; this device has format " +
                                             current + ": reflash this device with a newer Tet",
            "a register of another version is not taken, and the device says why");

    other.node->receive(root_mac, command(2, 2, tet::object_id(packages.partial)), 0);
    require(other.node->device().state().session == 2 && other.node->warning().empty(),
            "one of this version is, and the warning ends");
}

void deterministic_failures_wait_for_another_run(const Packages& packages) {
    Resident resident(player_mac);
    const auto broken = tet::test::package_variant(
        packages.partial, {.name = packages.partial_name, .revision = 2, .code = "throw new Error('broken bundle');"});
    const auto broken_id = resident.put(broken);
    resident.put(tet::encode(lineup(packages.partial_name, 1, {})));
    resident.follow(1, 1, broken_id);
    require(resident.node->status() == Status::Failed &&
                resident.node->problem().find("broken bundle") != std::string::npos,
            "a bundle that throws fails the load, with its error");

    const auto attempts = resident.node->_load_attempts;
    for (std::uint16_t number = 2; number < 6; ++number) {
        resident.put(tet::encode(lineup(packages.partial_name, number, {})));
        resident.node->poll(number);
    }

    require(resident.node->_load_attempts == attempts && resident.node->status() == Status::Failed,
            "unrelated library activity does not evaluate the broken game again");

    const auto good = resident.put(packages.partial);
    resident.follow(2, 2, good, 10);
    require(resident.node->status() == Status::Loaded && resident.node->problem().empty(),
            "a new session is evaluated again");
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
        resident.put(tet::encode(lineup(name, 1, {})));
        const auto before = heap::held;
        heap::reset();
        resident.follow(1, 1, game);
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
    Node root(flash.storage(), root_mac, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 7; });
    root.library().put(packages.partial);
    const auto items = root.library().items().size();
    root.library().put(tet::encode(lineup(
        packages.partial_name, 1,
        {{.match = tet::Setup::Row::mac_match, .id = player_mac, .class_name = "ghost"}})));

    require(refusal([&] { root.create_session(1, 0); }) ==
                "invalid setup: device 00000000002c: row 0: unknown class ghost",
            "a row of an unknown class is refused");
    require(refusal([&] {
                root.library().put(tet::encode(lineup(packages.partial_name, 3,
                                                      {{.match = tet::Setup::Row::mac_match, .id = player_mac},
                                                       {.match = tet::Setup::Row::mac_match, .id = player_mac}})));
            }) == "identifier listed twice in a setup",
            "a setup listing a device twice is never stored");
    require(root.library().items().size() == items + 1, "a refused setup is not stored");
    require(root.device().state().seq == 0, "session control is unchanged");
}

/// A root and one player device, connected directly. A device whose storage fails while receiving crashes.
struct Pair {
    Flash root_flash, player_flash;
    std::vector<std::uint8_t> game;
    std::string game_name;
    std::string class_name = "player";
    bool full;
    std::unique_ptr<Node> root, player;
    std::uint64_t now = 0;
    std::uint64_t booted = 0; ///< When the player device was: its clock counts from there.
    bool player_crashed = false;
    std::uint16_t number = 0;

    Pair(const Packages& packages, bool full_root)
        : game(full_root ? packages.full : packages.partial),
          game_name(full_root ? packages.full_name : packages.partial_name), full(full_root) {
        boot_root();
        boot_player();
    }

    ~Pair() {
        player.reset();
        root.reset();
    }

    void boot_root() {
        root.reset();
        root = std::make_unique<Node>(
            root_flash.storage(), root_mac, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 7; },
            full ? tet::RootType::Full : tet::RootType::Partial);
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

    /// A new setup and a session of it, created and loaded by the root.
    std::uint32_t create() {
        root->library().put(tet::encode(lineup(game_name, ++number, {})));
        return root->create_session(number, now);
    }

    void run(std::uint64_t duration) {
        for (const auto end = now + duration; now < end; now += 100) {
            root->poll(now);
            deliver([&] { player->poll(now - booted); });
        }
    }

    /// Events the player device played in its session; none while it waits for the session's objects.
    std::uint32_t sent() const {
        if (!player->partial() || !player->partial()->local())
            return 0;

        return player->partial()->local()->sequence() - 1;
    }

    /// One event of the player device's part: `discover` in the partial game, `open` in timers, which needs 10 s of
    /// the game played.
    bool play(std::uint64_t at) {
        return player->input(full ? "open" : "discover", at - booted);
    }

    /// The root's view of the player device in a game with a full root.
    const tet::partial::RootViews::Device& views() const {
        const auto* session = root->partial();
        const auto* device = session && session->views() ? session->views()->device(player_mac) : nullptr;
        require(device != nullptr, "the root keeps a view of the player device");
        return *device;
    }
};

void reloads_and_switches_keep_identities(const Packages& packages) {
    Pair pair(packages, false);
    pair.create();
    pair.run(15'000);
    require(pair.player->status() == Status::Loaded, "the player device fetched and loaded its part");

    const auto session = pair.player->device().state().session;
    pair.root->start(pair.now);
    for (unsigned i = 0; i < 3; ++i)
        require(pair.play(pair.now + i), "the player device plays");

    pair.run(1000);
    require(pair.player->device().state().session == session && pair.sent() == 3, "everything played in it");

    // A crash while storing the new register keeps the old session and its events.
    pair.player_flash.journal.readonly = true;
    pair.create();
    require(pair.player_crashed, "the player device crashed storing the register");
    pair.player_flash.journal.readonly = false;
    pair.boot_player();
    pair.player->poll(pair.now - pair.booted);
    require(pair.player->device().state().session == session && pair.sent() == 3, "nothing was released before the register");

    pair.run(4000);
    const auto second = pair.root->device().state().session;
    require(pair.player->device().state().session == second && pair.player->status() == Status::Loaded,
            "the restarted player device hears the new register and switches");
    require(!pair.player->device().active() && pair.sent() == 0, "the new session starts paused and empty");
    require(second != session, "every load of another session is a new session");
}

/// Power lost at each write of a session switch: the device keeps the previous session with its events, or has the new one,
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
        require(pair.play(pair.now), "an event of the current session");
        const auto before = pair.player->device().state();
        const auto sent = pair.sent();

        pair.player_flash.journal.writes_until_failure = cut;
        pair.create();
        pair.player_flash.journal.writes_until_failure = -1;

        if (!pair.player_crashed) {
            const auto& [mine, roots] = std::pair{pair.player->device().state(), pair.root->device().state()};
            require(cut > 0 && mine.seq == roots.seq && mine.session == roots.session && mine.session == roots.session,
                    "enough writes complete the switch");
            ++switched;
        } else {
            pair.boot_player();
            pair.player->poll(pair.now - pair.booted);
            const auto& after = pair.player->device().state();

            if (after.session == before.session) {
                require(after == before && pair.sent() == sent, "the previous session in force, with its events");
                ++kept;
            } else {
                const auto& roots = pair.root->device().state();
                require(after.seq == roots.seq && after.session == roots.session &&
                            pair.sent() == 0,
                        "or the new session, empty");
                ++switched;
            }
        }

        pair.run(4000);
        const auto& follows = pair.player->device().state();
        const auto& leads = pair.root->device().state();
        require(follows.seq == leads.seq && follows.session == leads.session && follows.timeline == leads.timeline,
                "then the player device follows the root");
    }

    require(kept > 0 && switched > 0, "both outcomes occur across the cuts");
    std::cout << "run switch cut at 16 write positions: previous session kept " << kept << ", new session " << switched << '\n';
}

void restarts_never_reuse_event_identities(const Packages& packages) {
    Pair pair(packages, true);
    pair.create();
    pair.run(15'000);
    require(pair.root->status() == Status::Loaded && pair.player->status() == Status::Loaded, "both load");

    pair.root->start(pair.now);
    pair.run(11'000);
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < 3; ++i)
            require(pair.play(pair.now), "the player device plays");

        pair.run(5000);
    }

    require(pair.sent() == 9 && pair.views().admitted == 9, "the root holds every event");

    const auto sent = pair.sent();
    pair.boot_player();
    pair.run(200);
    require(pair.sent() == sent, "the restarted player device recovers its sequence from its journal");
    require(pair.play(pair.now) && pair.sent() == sent + 1,
            "its next event takes the next sequence number");

    pair.boot_root();
    pair.boot_player();
    pair.run(3000);
    pair.root->start(pair.now);
    pair.run(200);
    require(pair.play(pair.now) && pair.sent() == sent + 2,
            "also after everything restarted");

    pair.run(10'000);
    require(pair.views().admitted == 11, "the root holds both: neither identity was reused");
    require(pair.views().view->actual() == pair.player->partial()->local()->state(), "and both agree");
}

/**
 * A device joins a session already under way, under either kind of root: the root admits it and takes its events. After
 * a reboot it is admitted already; a join with a class the game lacks is not admitted.
 */
void devices_join_mid_run(const Packages& packages, bool full) {
    Pair pair(packages, full);
    pair.player.reset();
    pair.create();
    pair.root->start(pair.now);
    pair.run(2000);
    const auto root = pair.root->device().state().admitted.size();
    require(!pair.root->device().state().admission(player_mac), "the session goes on without the device");

    pair.boot_player();
    pair.run(15'000);
    const auto& control = pair.root->device().state();
    require(control.admitted.size() == root + 1 && control.admission(player_mac) &&
                pair.player->status() == Status::Loaded && pair.player->device().active(),
            "the device joined the running session and loads its part");
    require(pair.play(pair.now) && pair.sent() == 1, "and plays");

    pair.run(2000);
    require(!full || pair.views().admitted == 1, "the root holds its event");

    const auto seq = control.seq;
    pair.boot_player();
    pair.run(5000);
    require(control.admitted.size() == root + 1 && pair.player->status() == Status::Loaded && pair.sent() == 1,
            "a rebooted device joins again with the same class, which the root admitted already");

    pair.class_name = "ghost";
    pair.boot_player();
    pair.run(5000);
    require(pair.player->status() == Status::Unassigned && !pair.play(pair.now),
            "a device has no list to fall back on: declaring a class the game lacks, it does not play");

    pair.root->receive(
        spare_mac, tet::JoinFrame{.session = static_cast<std::uint32_t>(control.session), .class_index = 7}.encode(),
        pair.now);
    require(control.admitted.size() == root + 1, "a join with a class the game lacks is not admitted");
}

/// A device the root does not answer plays and goes on asking, ever less often, says that it waits for the root, and
/// stops once the root answers.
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
    spare.put(tet::encode(lineup(packages.partial_name, 1, {})));
    spare.follow(1, 1, game, 0, false);
    require(spare.node->status() == Status::Loaded && spare.node->problem().empty(),
            "a device of a game with a partial root plays while it joins");

    for (; now <= 1'800'000; now += 100)
        spare.node->poll(now);

    require(!joins.empty() && joins[0] < 4000, "the first join within 4 s, at random");

    // Each wait twice the one before, from 2 s up to 60 s, and up to half as long again.
    for (std::size_t i = 1; i < joins.size(); ++i) {
        const auto wait = std::min<std::uint64_t>(2000ULL << std::min<std::size_t>(i - 1, 5), 60'000);
        const auto gap = joins[i] - joins[i - 1];
        require(gap >= wait && gap <= wait + wait / 2 + 100, "joins back off: 2 s, 4 s, 8 s ... up to 60 to 90 s");
    }

    require(joins.size() >= 22 && joins.size() <= 35, "so after the first minute at most once a minute");
    require(spare.node->status() == Status::Loaded && spare.node->problem() == "waiting for the root" &&
                !spare.node->error(),
            "which is no error");

    spare.node->receive(
        root_mac,
        tet::LinkFrame{.session = 1, .what = tet::LinkFrame::What::Joined, .joined = {{.id = spare_mac}}}.encode(), now);
    spare.node->poll(now);
    const auto asked = joins.size();

    for (const auto end = now + 300'000; now < end; now += 100)
        spare.node->poll(now);

    require(spare.node->status() == Status::Loaded && spare.node->problem().empty() && joins.size() == asked,
            "the root's answer ends it");
}

/// A device of the session goes on without the root, also after it restarts.
void members_play_without_the_root(const Packages& packages, bool full) {
    Pair pair(packages, full);
    pair.create();
    pair.run(15'000);
    pair.root->start(pair.now);
    pair.run(full ? 11'000 : 1000);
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

/// A device made the root keeps its own journal as it was and begins one of its own, empty: it holds no session, and
/// numbers its first one above the last command it knew of as a device, and above any other root's it hears.
void a_device_made_the_root_numbers_above_what_it_knew(const Packages& packages, bool full) {
    Pair pair(packages, full);
    const auto old = pair.create();
    pair.run(15'000);
    pair.root->start(pair.now);
    pair.run(full ? 11'000 : 1000);
    require(pair.play(pair.now), "the device plays");
    pair.run(1000);
    const auto known = pair.player->device().state().seq;
    const auto journal = pair.player_flash.journal.bytes;
    require(known != 0 && pair.player->device().state().session == old, "the device follows the root's session");

    pair.player.reset();
    esp_partition_t root_journal{16 * 4096};
    {
        Node root(
            Node::Storage{.journal = &root_journal,
             .library = &pair.player_flash.library_files,
             .device_journal = &pair.player_flash.journal},
            player_mac, "generic", "player", tet::bayou::link_datagram_bytes, true, [] { return 3; },
            full ? tet::RootType::Full : tet::RootType::Partial);
        require(root.is_root() && root.status() == Status::Idle && root.device().state().seq == 0,
                "the new root holds no session");
        require(root.device().floor() == known, "it knows the last command it heard as a device");
        require(root.library().contains(pair.root->device().state().game), "it keeps its library");

        // The old root goes on commanding: the new one plays none of its sessions, and numbers above them.
        pair.root->pause(pair.now);
        pair.root->start(pair.now);
        root.receive(root_mac, tet::encode(tet::RegisterPacket{.state = pair.root->device().state(), .time = 1}),
                     1000);
        require(root.device().state().seq == 0, "it does not take another root's session");
        require(root.device().floor() == pair.root->device().state().seq, "it numbers above it");

        root.library().put(tet::encode(lineup(pair.game_name, 9, {})));
        const auto session = root.create_session(9, 2000);
        require(root.device().state().root == player_mac && root.device().state().seq > pair.root->device().state().seq &&
                    session > old,
                "its first session is above every command it knew of");
    }

    require(pair.player_flash.journal.bytes == journal, "the device's own journal is left as it was");
}

/**
 * The root's own inputs, between two polls, whose rules ask whether a storm is underway (docs/sessions.md#lasting-events):
 * just after one began, or just after one ended. The root's timeline holds each storm at the time of the input that began
 * it, so that a restart replays the same from the journal.
 */
void a_root_replays_inputs_that_ask_what_is_underway(const Packages& storms, bool full, bool ended) {
    Pair pair(storms, full);
    pair.create();
    pair.run(5000);
    pair.root->start(pair.now);
    pair.run(1000);

    const auto input = [&](const char* name, std::uint64_t after) { return pair.root->input(name, pair.now + after); };
    const auto state = [&] { return pair.root->partial()->root()->state(); };

    // The last poll of `run` was 100 ms before `now`.
    require(!input("call", 0), "no call counts before a storm");

    if (ended) {
        // At a poll, so that the storm lasts until `now` after the run below.
        pair.root->poll(pair.now);
        require(input("storm", 0), "a storm of 2 s begins");
        pair.run(2000);
        require(!input("call", 1) && input("storm", 1), "it has ended, so another begins");
    } else {
        require(input("storm", 10), "a storm begins");
        require(input("call", 20) && !input("storm", 20), "and is underway just after");
    }

    pair.now += 100;
    pair.root->poll(pair.now);
    const auto before = state();

    pair.boot_root();
    pair.run(1000);
    require(pair.root->status() == Status::Loaded && pair.root->problem().empty(), "the restarted root plays on");
    require(state() == before, "from the same state");
}

/// A root whose library lost its session's setup and game, as `wipelib` leaves it, plays on in its main loop: it says
/// what it waits for, answers the organizer's commands with what is missing, and loads once both are stored again.
void a_root_without_its_sessions_objects_waits_for_them(const Packages& packages, bool full) {
    Pair pair(packages, full);
    pair.create();
    pair.run(15'000);
    require(pair.player->status() == Status::Loaded, "the player device plays");

    pair.root.reset();
    pair.root_flash.library_files = bricks::tet::MemoryFileStore{64 * 4096};
    pair.root = std::make_unique<Node>(
        pair.root_flash.storage(), root_mac, "generic", "game", tet::bayou::link_datagram_bytes, true, [] { return 7; },
        full ? tet::RootType::Full : tet::RootType::Partial);
    wire(*pair.root, [&](const std::vector<std::uint8_t>& bytes) {
        pair.deliver([&] { pair.player->receive(root_mac, bytes, pair.now - pair.booted); });
    });

    // Polls past two rounds of telling devices their classes, and hears the player device join, without throwing.
    pair.run(13'000);
    require(pair.root->status() == Status::Waiting && pair.root->problem() == "waiting for setup 1",
            "the root says that it waits for its setup");
    require(refusal([&] { pair.root->listed_devices(); }) == "setup 1 is not in the library",
            "the organizer's list says what is missing");

    pair.root->library().put(tet::encode(lineup(pair.game_name, 1, {})));
    pair.run(1000);
    require(pair.root->problem().starts_with("waiting for game "), "then that it waits for its game");
    require(refusal([&] { pair.root->listed_devices(); }).starts_with("game "), "and the list says so");

    pair.root->library().put(pair.game);
    pair.run(15'000);
    require(pair.root->status() == Status::Loaded && pair.root->problem().empty(), "with both, the root loads");
    require(!pair.root->listed_devices().empty(), "and lists its devices");
}

/// A root that becomes an ordinary device leaves its journal unused; once the root again, without its journal being
/// cleared, it commands the same session. Cleared, it holds none.
void a_root_that_falls_back_keeps_its_journal(const Packages& packages, bool full) {
    Pair pair(packages, full);
    const auto session = pair.create();
    pair.run(15'000);
    pair.root->start(pair.now);
    pair.run(1000);
    require(pair.player->heard_root(pair.now - 3000) && !pair.root->heard_root(0),
            "a device hears the root advertise itself, and the root hears no other root");
    pair.root.reset();
    const auto journal = pair.root_flash.journal.bytes;

    esp_partition_t device_journal{16 * 4096};
    const auto storage = [&](bool root) {
        return Node::Storage{.journal = root ? &pair.root_flash.journal : &device_journal,
                             .library = &pair.root_flash.library_files,
                             .device_journal = root ? std::optional<bricks::chronicler::PartitionHandle>(&device_journal)
                                                    : std::nullopt};
    };
    {
        Node device(storage(false), root_mac, "generic", "player", tet::bayou::link_datagram_bytes, false,
                    [] { return 3; });
        device.poll(0);
        require(!device.is_root() && device.status() == Status::Idle, "the former root plays no session of its own");
    }

    require(pair.root_flash.journal.bytes == journal, "its root journal stays as it was");
    {
        Node root(storage(true), root_mac, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 3; },
                  full ? tet::RootType::Full : tet::RootType::Partial);
        root.poll(pair.now);
        require(root.device().state().session == session && root.device().state().root == root_mac,
                "the root again, it commands its session");
        root.pause(pair.now + 100);
        require(!root.device().state().timeline.running(), "and can pause it");
    }

    Node::clear_root_journal(&pair.root_flash.journal);
    Node root(Node::Storage{.journal = &pair.root_flash.journal, .library = &pair.root_flash.library_files,
               .device_journal = &device_journal},
              root_mac, "generic", "", tet::bayou::link_datagram_bytes, true, [] { return 3; });
    require(root.device().state().seq == 0 && root.status() == Status::Idle, "with its journal cleared, it has none");
}

void listening_and_holding_decide_the_root() {
    using Verdict = tet::RootListen::Verdict;
    const tet::RootListen listen(1000);
    require(tet::root_listen_ms > 2 * tet::Replicator::advertise_period_ms * 5 / 4 - 1, "two advertisements at most");
    require(listen.poll(1000 + tet::root_listen_ms - 1, false) == Verdict::Listening, "it listens a while");
    require(listen.poll(1000 + tet::root_listen_ms, false) == Verdict::Root, "and is the root if it heard none");
    require(listen.poll(1500, true) == Verdict::Device, "another root makes it an ordinary device");

    tet::RootHold hold;
    require(!hold.poll(1000, true) && !hold.poll(3000, false), "a short press does nothing");
    require(!hold.poll(3100, true) && !hold.poll(6099, true) && hold.poll(6100, true), "three seconds held make it");
    require(!hold.poll(9200, true), "once");

    tet::RootHold late;
    require(!late.poll(9900, false) && !late.poll(10'000, true) && !late.poll(20'000, true),
            "a hold that begins after the first ten seconds is the game's");

    tet::RootHold early;
    require(!early.poll(0, true) && early.poll(3000, true), "a hold from power-on counts");

    using Change = tet::RootRole::Change;
    tet::RootRole device(tet::RootSetting::Device, 0);
    require(!device.is_root() && !device.listening_since(), "an ordinary device listens for nothing");
    require(device.poll(100, 100, true, false, false) == Change::None, "nor does another root change it");
    require(device.poll(200, 200, false, false, true) == Change::Root && device.is_root(), "the console makes it the root");
    require(device.poll(300, 300, false, false, true) == Change::None, "once");

    tet::RootRole made(tet::RootSetting::Made, 0);
    require(made.is_root() && !made.listening_since(), "made the root by `root 1`, it is the root without listening");

    tet::RootRole former(tet::RootSetting::Root, 500);
    require(!former.is_root() && former.listening_since() == 500u, "a former root listens first, as a device");
    require(former.poll(500 + tet::root_listen_ms - 1, 0, false, false, false) == Change::None, "for a while");
    require(former.poll(500 + tet::root_listen_ms, 0, false, false, false) == Change::Root && former.is_root(),
            "and is the root again if it heard none");

    tet::RootRole fallen(tet::RootSetting::Root, 500);
    require(fallen.poll(2000, 1500, true, false, false) == Change::Device && !fallen.is_root() &&
                !fallen.listening_since(),
            "another root makes it an ordinary device");
    require(fallen.poll(9000, 8000, false, false, false) == Change::None, "for good");

    tet::RootRole held(tet::RootSetting::Root, 0);
    require(held.poll(0, 0, false, true, false) == Change::None, "the buttons are held");
    require(held.poll(3000, 3000, false, true, false) == Change::Root && held.confirmed(),
            "held through listening, they make it the root at once");

    tet::RootRole root(tet::RootSetting::Made, 0);
    root.poll(0, 0, false, true, false);
    require(root.poll(3000, 3000, false, true, false) == Change::None && root.confirmed(),
            "on the root, the buttons only show that it is");
}

void legacy_control_storage_is_cleared_explicitly(const Packages& packages) {
    Flash flash;
    {
        // Older firmware's session-control partition, `tet_control`, at the start of what is now `tet_journal`.
        esp_partition_t control{8 * 4096};
        auto legacy = bricks::chronicler::Chronicler::create(&control, 1, false);
        std::vector<std::uint8_t> record;
        tet::detail::put(record, 0x32435942, 4);
        tet::detail::put(record, 1000, 8);
        tet::detail::put(record, 4, 8);
        const auto encoded = tet::encode(tet::Register{.seq = 4, .session = 4, .root = root_mac});
        record.insert(record.end(), encoded.begin(), encoded.end());
        record.push_back(0);
        legacy.push(record, true);
        std::copy(control.bytes.begin(), control.bytes.end(), flash.journal.bytes.begin());
    }

    const auto boot = [&] {
        Node(flash.storage(), player_mac, "generic", "player", tet::bayou::link_datagram_bytes, false, [] { return 1; });
    };
    require(refusal(boot) == "the journal is of another Tet format than this device's (" +
                                 std::to_string(tet::format_version) + "): erase it with wipe",
            "legacy storage is refused, not wiped");

    std::uint64_t game = 0;
    {
        // The library is independent of session control.
        tet::Library library(flash.library_files);
        game = library.put(packages.partial);
    }

    require(refusal([&] { Node::clear_legacy_session_control(flash.storage(), true); }) ==
                "a root's session control is never cleared: new sessions could reuse its session ids",
            "a root keeps its session counter");

    flash.journal.readonly = true;
    require(!refusal([&] { Node::clear_legacy_session_control(flash.storage(), false); }).empty(), "a failed clear throws");
    require(!refusal(boot).empty(), "and an interrupted clear still refuses to boot");

    flash.journal.readonly = false;
    Node::clear_legacy_session_control(flash.storage(), false);
    {
        Node node(flash.storage(), player_mac, "generic", "player", tet::bayou::link_datagram_bytes, false,
                  [] { return 1; });
        require(node.device().state().seq == 0 && node.status() == Status::Idle, "cleared storage boots blank");
        require(node.library().contains(game), "the library is kept");
        node.receive(root_mac, command(4, 99, 4), 0);
    }

    require(refusal([&] { Node::clear_legacy_session_control(flash.storage(), false); }) ==
                "session-control storage is current; refusing to clear it",
            "current storage is never cleared, as that could reuse event identities");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_loading_tests <bayou_js directory>");
    const auto read = [&](const char* partial, const char* full) {
        Packages out{.partial = tet::test::read_package(argv[1], partial), .full = tet::test::read_package(argv[1], full)};
        out.partial_name = tet::decode_package_index(out.partial).name;
        out.full_name = tet::decode_package_index(out.full).name;
        return out;
    };
    const auto packages = read("partial", "timers");

    unassigned_devices_need_no_game(packages);
    invalid_assignments_do_not_run(packages);
    missing_objects_are_retried(packages);
    packages_of_another_format_are_refused(packages);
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
    a_device_made_the_root_numbers_above_what_it_knew(packages, false);
    a_device_made_the_root_numbers_above_what_it_knew(packages, true);
    a_root_that_falls_back_keeps_its_journal(packages, false);
    a_root_that_falls_back_keeps_its_journal(packages, true);
    a_root_without_its_sessions_objects_waits_for_them(packages, false);
    a_root_without_its_sessions_objects_waits_for_them(packages, true);

    const auto storms = read("root-lasting-partial", "root-lasting-full");

    for (const bool full : {false, true}) {
        a_root_replays_inputs_that_ask_what_is_underway(storms, full, false);
        a_root_replays_inputs_that_ask_what_is_underway(storms, full, true);
    }

    listening_and_holding_decide_the_root();
    std::cout << "Node loading, retry, validation and restart tests passed\n";
}
