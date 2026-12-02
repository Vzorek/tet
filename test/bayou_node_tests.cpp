#include "bricks/tet/bayou/root_services.hpp"

#include <filesystem>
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

struct Flash {
    esp_partition_t control{8 * 4096}, journal{8 * 4096}, a{32 * 4096}, b{32 * 4096};
    tet::Node::Storage storage() {
        return {&control, &journal, &a, &b};
    }
};

int main(int argc, char** argv) {
    require(argc == 2);
    std::ifstream input(std::string(argv[1]) + "/combat/package.bin", std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    require(!bytes.empty());
    const auto package = tet::decode_package(bytes);
    require(package.paused_events == tet::Package::PausedEvents::Keep);
    const auto directory = std::filesystem::temp_directory_path() / ("tet-node-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    {
        Flash flash;
        tet::Node root(flash.storage(), 11, "generic", 184, true, [] { return 7; }, tet::RootType::Full);
        auto unsupported = bytes;
        unsupported[8 + package.name.size()] = static_cast<std::uint8_t>(tet::Package::PausedEvents::Discard);
        root.library().put(unsupported);
        const tet::Setup setup{.name = "unsupported", .revision = 1, .game = package.name, .entries = {}};
        std::string refused;
        try {
            root.create_session(root.library().put(tet::encode(setup)), 0);
        } catch (const std::runtime_error& error) {
            refused = error.what();
        }

        require(refused == "retroactive pause discard is not supported by runtime sessions");
        require(root.device().state().seq == 0);
    }

    {
        Flash flash;
        tet::Node mini(flash.storage(), 33, "generic", 184, true, [] { return 12; });
        const auto full_id = mini.library().put(bytes);
        require(!mini.can_host(full_id));
        std::ifstream mini_input(std::string(argv[1]) + "/mini/package.bin", std::ios::binary);
        std::vector<std::uint8_t> mini_bytes{std::istreambuf_iterator<char>(mini_input), {}};
        const auto mini_package = tet::decode_package(mini_bytes);
        const auto mini_id = mini.library().put(mini_bytes);
        require(mini.can_host(mini_id));
        const auto setup_id = mini.library().put(
            tet::encode(tet::Setup{.name = "mini",
                                   .revision = 1,
                                   .game = mini_package.name,
                                   .entries = {{.mac = 44, .class_name = "player", .choices = {}}}}));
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
        for (unsigned i = 0; i < 8; ++i)
            require(player.submit(2, {1}, i + 2) == bayou::Result::Applied);

        require(player.submit(2, {1}, 10) == bayou::Result::Full);
        player.poll(40000);
        require(history_packets == 0);
        require(player.owner(2)->progress().committed == 0);
        mini.pause(40001);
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
        const tet::Setup setup{.name = "policy",
                               .revision = 1,
                               .game = package.name,
                               .entries = {{.mac = 22, .class_name = "game", .choices = {}}}};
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

    Flash root_flash, player_flash;
    std::uint64_t session_id = 0;
    {
        auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        tet::Node root(root_flash.storage(), 11, "generic", 184, true, [] { return 7; }, tet::RootType::Full, services);
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        const auto game = root.library().put(bytes);
        require(player.library().put(bytes) == game);
        const tet::Setup setup{.name = "combat",
                               .revision = 1,
                               .game = package.name,
                               .entries = {{.mac = 22, .class_name = "game", .choices = {}}}};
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
        require(player.render()->starts_with("paused "));
        root.start(1);
        require(!player.input("unmapped", 1));
        partition = true;
        require(root.submit(2, {1}, 10) == bayou::Result::Applied);
        require(player.input("kill", 20));
        require(player.render() == "100:0:0");
        partition = false;
        for (now = 100; now < 50000; now += 100) {
            root.poll(now);
            player.poll(now);
            if (now == 20000)
                require(root.owner(2)->progress().committed == 2);
        }

        require(player.render() == "0:0:1");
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
        partition = true;
        root.pause(now);
        // The disconnected player has not learned about the pause yet.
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
        require(player.render()->starts_with("paused "));
        require(root.checkpoint() && player.checkpoint());
    }

    {
        auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                              .total_arena_bytes = bayou::SessionGame::arena_bytes});
        tet::Node root(root_flash.storage(), 11, "generic", 184, true, [] { return 7; }, tet::RootType::Full, services);
        tet::Node player(player_flash.storage(), 22, "generic", 184, false, [] { return 9; });
        root.poll(0);
        player.poll(0);
        require(root.problem().empty() && player.problem().empty());
        require(root.device().state().session == session_id);
        require(player.render() == "paused 0:0:1");
        require(root.owner(2)->view() == player.owner(2)->view());
        require(root.owner(2)->progress().committed == 23);
    }

    std::filesystem::remove_all(directory);
    std::cout << "runtime Node sessions, partition reconciliation and restart passed\n";
}
