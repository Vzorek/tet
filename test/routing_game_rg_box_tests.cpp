// The routing game's `rg_box` router adapter (ts/games/routing-game/router-rg-box.ts, tet/docs/rg-box.md) in the real
// runtime: a router of device type `rg_box`, linked into the setup by its discovered identifier, renders the box screen
// in mQuickJS, its touch buttons start its process or only open and close a popup, and it hosts a truck card through
// the firmware's card workflow (tet/devices/rg_box/card_workflow.hpp) with the screen's default plan, one `tap` visit.
// The other router is `generic`; the root plays the organizer. Every node hears every other.
#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/node.hpp"
#include "support/fake_card.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "../devices/rg_box/interaction.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <source_location>
#include <string>

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

struct Flash {
    esp_partition_t journal{144 * 4096}, a{32 * 4096}, b{32 * 4096};

    tet::test::Node::Storage storage() {
        return {&journal, &a, &b};
    }
};

constexpr std::uint32_t blue = 2;
constexpr std::uint64_t root_mac = 11, box_mac = 22, c_mac = 23;

/// A truck card's state as its class lays it out (tet/docs/state-layout.md): colour, crashed, load, then the ring.
constexpr std::size_t load = 2;

} // namespace

int main(int argc, char** argv) {
    using Outcome = bayou::Host::Visit::Outcome;
    require(argc == 2, "usage: routing_game_rg_box_tests <bayou-js-dir>");
    const auto bytes = tet::test::read_package(argv[1], "routing");
    const auto package = tet::decode_package_index(bytes);

    const auto key = [&](const std::string& name) {
        const auto found = std::ranges::find(package.keys, std::string_view(name), [](const auto& k) { return k.name; });
        require(found != package.keys.end(), "a routing game setup key");
        return found->key;
    };

    // Router B, the box: a blue source of two units every 2 s, linked to C. Router C: a destination of one blue unit.
    const auto values = [&](std::uint32_t letter, std::uint32_t links, std::uint32_t in1, std::uint32_t in1_amount,
                            std::uint32_t out, std::uint32_t out_amount) {
        std::vector<tet::Setup::Value> row;
        for (const auto& [name, value] :
             {std::pair{"router", letter}, {"links", links}, {"duration", 2000u}, {"in1", in1}, {"in1Amount", in1_amount},
              {"in2", 0u}, {"in2Amount", 0u}, {"in3", 0u}, {"in3Amount", 0u}, {"out", out}, {"outAmount", out_amount},
              {"capacity", 20u}, {"duty", 1u}})
            row.push_back({.key = key(name), .value = value});
        return row;
    };

    tet::test::FakeCard card(7, 45);
    tet::Setup setup{.name = "routing",
                     .revision = 1,
                     .game = package.name,
                     .entries = {{.mac = c_mac, .values = values(2, 1u << 1, blue, 1, 0, 0)}},
                     .cards = {{.match = tet::Setup::Card::uid_match,
                                .uid = card.id(),
                                .class_name = "truck",
                                .values = {{.key = key("colour"), .value = blue}}}}};

    char pattern[] = "/tmp/tet-routing-rg-box-XXXXXX";
    require(::mkdtemp(pattern) != nullptr, "a temporary archive directory");
    const std::filesystem::path directory = pattern;
    auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                          .total_arena_bytes = bayou::SessionGame::arena_bytes});
    Flash root_flash, box_flash, c_flash;
    tet::test::Node root(root_flash.storage(), root_mac, "generic", "organizer", bayou::link_datagram_bytes, true,
                         [] { return 7; }, tet::RootType::Full, std::move(services));
    tet::test::Node box(box_flash.storage(), box_mac, "rg_box", "router", bayou::link_datagram_bytes, false,
                        [] { return 1; });
    tet::test::Node c(c_flash.storage(), c_mac, "generic", "router", bayou::link_datagram_bytes, false, [] { return 2; });
    std::array<std::pair<tet::test::Node*, std::uint64_t>, 3> nodes{{{&root, root_mac}, {&box, box_mac}, {&c, c_mac}}};

    std::uint64_t now = 0;
    for (const auto& [from, from_mac] : nodes) {
        wire(*from, [&, from_mac](const auto& frame) {
            for (const auto& [to, to_mac] : nodes) {
                if (to_mac != from_mac)
                    to->receive(from_mac, frame, now);
            }
        });
    }

    const auto run = [&](std::uint64_t until) {
        for (; now < until; now += 100) {
            for (const auto& [node, mac] : nodes)
                node->poll(now);
        }
    };
    const auto shown = [&](tet::test::Node& node) {
        node.tick(now);
        return node.hardware()._shown.value_or("");
    };

    // The box's row by its identifier, as the setup tool links a box the organizer named on its screen: the root
    // resolves "B" from the box's discovery advertisement and adds the row under the box's MAC.
    box.set_identifier("B");
    run(1000);
    require(root.linkDeviceByIdentifier(setup, "B", values(1, 1u << 2, 0, 0, blue, 2), now) == box_mac,
            "the root links the box by its identifier");

    root.library().put(bytes);
    const auto session = root.create_session(root.library().put(tet::encode(setup)), now);
    require(session != 0, "a session");
    // The routers fetch the setup and the package from the root over the airtime budget, which takes some seconds.
    const auto loaded = [&] {
        return box.status() == tet::test::Node::Status::Loaded && c.status() == tet::test::Node::Status::Loaded;
    };
    for (const auto until = now + 60'000; !loaded() && now < until;)
        run(now + 1000);

    require(box.status() == tet::test::Node::Status::Loaded && c.status() == tet::test::Node::Status::Loaded,
            "both routers load the run");

    // Paused, the box shows its letter and role with its buttons disabled.
    auto screen = shown(box);
    require(screen.find("\"rg_box\":1") != std::string::npos, "an rg_box screen");
    require(screen.find("\"title\":\"B / source\"") != std::string::npos, "B is a source");
    require(screen.find("Paused") != std::string::npos && screen.find("\"enabled\":false") != std::string::npos,
            "paused, nothing can be pressed");
    require(screen.find("\"card\"") == std::string::npos, "no card plan: a tap is one visit");
    require(shown(c) == "paused C destination blue=0/20 idle done=0", "C is the destination");

    root.start(now);
    run(now + 1000);

    // Details and Close are presentation only; Start beneath the popup does nothing.
    require(!box.input("secondary", now), "Details makes no event");
    require(shown(box).find("\"title\":\"Process / source\"") != std::string::npos, "Details opens the popup");
    require(!box.input("primary", now), "Start under the popup makes no event");
    require(!box.input("back", now), "Close makes no event");
    require(shown(box).find("\"popup\"") == std::string::npos, "Close closes the popup");

    // Start starts the process; the rules finish it 2 s later, with nothing pressed.
    require(box.input("primary", now), "Start makes `start`");
    screen = shown(box);
    require(screen.find("Processing") != std::string::npos && screen.find("\"countdownSeconds\":2") != std::string::npos,
            "the box shows the process running and its remaining seconds");
    run(now + 2500);
    screen = shown(box);
    require(screen.find("blue: 2/20") != std::string::npos && screen.find("Completed: 1") != std::string::npos,
            "the scheduled finish stores the output");

    // The truck at the box, through the firmware's card workflow and the screen's default plan: one `tap` visit, and
    // the card's onEnter loads what the box stores.
    const auto tap = [&](tet::test::Node& router) {
        bayou::CardImage::Slot slot{};
        router.hardware()._guest = tet::GuestType::Card;
        const auto outcome = tet::rg_box::visit_card(tet::rg_box::Screen{}.card, [&](const std::string& input) {
            const auto result = router.visit(card, input, now);
            router.poll(now);
            if (result.outcome == Outcome::Committed) {
                slot = result.slot;
                return tet::rg_box::CardResult::Applied;
            }
            return result.outcome == Outcome::NoEvent ? tet::rg_box::CardResult::Skipped : tet::rg_box::CardResult::Stop;
        });
        require(outcome.applied && !outcome.stopped, "the card workflow commits the visit");
        router.hardware()._guest.reset();
        run(now + 200);
        return slot;
    };
    require(tap(box).state[load] == 2, "a first visit loads the box's two units");
    require(shown(box).find("blue: 0/20") != std::string::npos, "the box gave them");

    // Over the link to C: one unit of duty, the other unloaded; C's destination completes and the round is won.
    require(tap(c).state[load] == 0, "the hop unloads");
    require(c.input("tick", now), "C starts");
    run(now + 5000);
    require(shown(c).ends_with(" WON"), "C won");
    screen = shown(box);
    require(screen.find("WON") != std::string::npos &&
                screen.find("\"sound\":{\"cue\":\"points\",\"id\":\"won\"}") != std::string::npos,
            "the box shows the win and asks for the points cue");

    for (const auto& [node, mac] : nodes)
        require(node->error() == std::nullopt, "nobody failed");

    std::filesystem::remove_all(directory);
    std::cout << "the routing game's rg_box router passed\n";
}
