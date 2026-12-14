// The routing game's `rg_box` router adapters (ts/games/routing-game/*-rg-box.ts, docs/devices.md) in the real
// runtime: router B, a source of device type `rg_box`, matched in the setup by its persistent name, renders the box
// screen in mQuickJS through the board's render API, its touch buttons start its process or only open and close a popup,
// and it hosts truck cards, one visit a card. Its screen says what a visit did and its cue plays: a delivery, a crash
// or a refusal. Router C, the sink, is `generic`; the
// root plays the organizer and replays both routers' records. Every node hears every other.
#include "bricks/tet/node.hpp"
#include "support/fake_card.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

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
    esp_partition_t journal{144 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};

    tet::test::Node::Storage storage() {
        return {.journal = &journal, .library = &library_files};
    }
};

constexpr std::uint8_t blue = 2;
constexpr std::uint64_t root_mac = 11, box_mac = 22, c_mac = 23;

/// A truck card's state as its class lays it out (docs/storage.md): its info, colour, duty and the game's round (two
/// bytes), then intact, load and the ring.
constexpr std::size_t intact = 4, load = 5;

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

    // Router B, the box: a source of two blue units every 2 s. Router C: the sink, of one blue unit, linked to B; B
    // has no link to C, so a truck from C crashes at B. The routers are A, B and C, B the second. Each router's row matches its persistent name, which gives its
    // letter; a card's row matches its colour, which gives its class and the colour it carries.
    const auto value = [&](const char* name, std::uint32_t v) {
        return tet::Setup::Value{.key = key(name), .value = v};
    };
    tet::test::FakeCard card(7, 45), second(8, 45);
    require(bayou::CardStore::write_label(card, {.colour = blue, .marking = 1}) == bayou::CardStore::Status::Ok &&
                bayou::CardStore::write_label(second, {.colour = blue, .marking = 2}) == bayou::CardStore::Status::Ok,
            "the organizer labels both cards blue");
    using Row = tet::Setup::Row;
    tet::Setup setup{.number = 1,
                     .name = "routing",
                     .game = package.name,
                     .info = {value("duty", 1), value("round", 900)},
                     .names = {{.key = key("routers"), .names = {"A", "B", "C"}}},
                     .rows = {{.match = Row::name_match,
                               .name = "B",
                               .class_name = "source",
                               .values = {value("router", 1), value("links", 0), value("duration", 2000), value("capacity", 20),
                                          value("out", blue), value("outAmount", 2)}},
                              {.match = Row::name_match,
                               .name = "C",
                               .class_name = "sink",
                               .values = {value("router", 2), value("links", 1u << 1), value("duration", 2000), value("in1", blue),
                                          value("in1Amount", 1), value("in2", 0), value("in2Amount", 0),
                                          value("in3", 0), value("in3Amount", 0)}},
                              {.match = Row::colour_match, .colour = blue, .class_name = "truck"}}};

    Flash root_flash, box_flash, c_flash;
    tet::test::Node root(root_flash.storage(), root_mac, "generic", "game", bayou::link_datagram_bytes, true,
                         [] { return 7; }, tet::RootType::Full);
    tet::test::Node box(box_flash.storage(), box_mac, "rg_box", "", bayou::link_datagram_bytes, false,
                        [] { return 1; });
    tet::test::Node c(c_flash.storage(), c_mac, "generic", "", bayou::link_datagram_bytes, false, [] { return 2; });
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
    // A generic router's text; for the box, the last call of each part of its screen, one a line, and whether its popup
    // is open.
    const auto shown = [&](tet::test::Node& node) {
        node.tick(now);
        const auto& hardware = node.hardware();
        std::string screen = hardware._shown.value_or("");
        for (const auto* call : {"screen.title", "screen.body", "screen.status"}) {
            if (const auto told = hardware.told(call); !told.empty())
                screen += told + "\n";
        }
        for (const auto& told : hardware._told) {
            if (told.starts_with("screen.button(") || told.starts_with("screen.popupButton("))
                screen += told + "\n";
        }
        const auto open = std::ranges::find_if(hardware._told.rbegin(), hardware._told.rend(), [](const auto& told) {
            return told.starts_with("screen.popup(") || told == "screen.closePopup()";
        });
        if (open != hardware._told.rend() && open->starts_with("screen.popup("))
            screen += *open + "\n";
        return screen;
    };
    // The box's sounds since the last call of this.
    const auto sounds = [&](tet::test::Node& node) {
        std::string played;
        auto& told = node.hardware()._told;
        for (const auto& call : told) {
            if (call.starts_with("playSound("))
                played += call;
        }
        std::erase_if(told, [](const auto& call) { return call.starts_with("playSound("); });
        return played;
    };

    // The routers' names, as the organizer gives each box one on its screen.
    box.set_identifier("B");
    c.set_identifier("C");

    root.library().put(bytes);
    root.library().put(tet::encode(setup));
    const auto session = root.create_session(setup.number, now);
    require(session != 0, "a session");
    // The routers fetch the setup and the package from the root over the airtime budget, which takes some seconds.
    const auto loaded = [&] {
        return box.status() == tet::test::Node::Status::Loaded && c.status() == tet::test::Node::Status::Loaded;
    };
    for (const auto until = now + 600'000; !loaded() && now < until;)
        run(now + 1000);

    require(box.status() == tet::test::Node::Status::Loaded && c.status() == tet::test::Node::Status::Loaded,
            "both routers load the session");

    // Paused, the box shows its letter and role with its buttons disabled.
    auto screen = shown(box);
    require(screen.find("screen.title(B / source)") != std::string::npos, "B is a source");
    require(screen.find("Paused") != std::string::npos && screen.find("screen.button(primary,Start,0)") != std::string::npos,
            "paused, nothing can be pressed");
    require(shown(c) == "paused C sink blue=0/1 idle done=0", "C is the sink, its input against what a session needs");

    // The root just served both routers the whole game: its airtime budget may hold the start back a little.
    root.start(now);

    for (const auto until = now + 5000; !box.device().state().timeline.running() && now < until;)
        run(now + 100);

    run(now + 1000);

    // Details and Close are presentation only; Start beneath the popup does nothing.
    require(!box.input("secondary", now), "Details makes no event");
    require(shown(box).find("screen.popup(Process / source") != std::string::npos, "Details opens the popup");
    require(!box.input("primary", now), "Start under the popup makes no event");
    require(!box.input("back", now), "Close makes no event");
    require(shown(box).find("screen.popup(") == std::string::npos, "Close closes the popup");

    // Start starts the process; the rules finish it 2 s later, with nothing pressed.
    require(box.input("primary", now), "Start makes `start`");
    screen = shown(box);
    require(screen.find("Processing") != std::string::npos && screen.find("screen.status(B,2)") != std::string::npos,
            "the box shows the process running and its remaining seconds");
    run(now + 2500);
    screen = shown(box);
    require(screen.find("blue: 2/20") != std::string::npos && screen.find("Completed: 1") != std::string::npos,
            "the scheduled finish stores the output");

    // A truck at the box: one visit, which the card's onEnter decides. What it did, the box shows and cues once the
    // visit is done.
    const auto tap = [&](tet::test::Node& router, tet::test::FakeCard& truck) {
        std::optional<bayou::CardImage::Slot> slot;
        router.hardware()._guest = tet::GuestType::Card;
        sounds(router);
        const auto result = router.visit(truck, "", now);
        router.poll(now);

        if (result.outcome == Outcome::Committed)
            slot = result.slot;

        auto screen = shown(router);
        screen += sounds(router);
        router.hardware()._guest.reset();
        run(now + 200);
        return std::pair{slot, screen};
    };
    const auto [first, delivered] = tap(box, card);
    require(first && first->state[load] == 2, "a first visit loads the box's two units");
    require(delivered.find("playSound(accept)") != std::string::npos, "a delivery plays the accept cue");
    require(shown(box).find("blue: 0/20") != std::string::npos, "the box gave them");

    // Over the link to C: one unit of duty, the other unloaded; the sink completes and the round is won.
    require(tap(c, card).first->state[load] == 0, "the hop unloads");
    require(c.input("tick", now), "C starts");
    run(now + 5000);
    require(shown(c).ends_with(" WON"), "C won");
    screen = shown(box);
    require(screen.find("WON") != std::string::npos &&
                sounds(box) == "playSound(points)",
            "the box shows the organizer's win and plays the points cue, once");

    // The second card starts at C; B has no link from C, so at B it crashes: the box says so and plays the error
    // cue, the win shown or not. Crashed, it is refused there: the box says that too and plays the drop cue.
    require(tap(c, second).first.has_value(), "a first visit at C");
    const auto [wreck, crash] = tap(box, second);
    require(wreck && wreck->state[intact] == 0, "a hop over no link crashes the truck");
    require(crash.find("Crashed") != std::string::npos && crash.find("playSound(error)") != std::string::npos,
            "the box shows the crash and plays the error cue");
    root.pause(now);
    run(now + 1000);
    const auto [refused, refusal] = tap(box, second);
    require(!refused, "a crashed truck is refused");
    require(refusal.find("Refused") != std::string::npos && refusal.find("playSound(drop)") != std::string::npos,
            "the box shows the refusal and plays the drop cue");

    // The root replays every record of both routers: its views of them are each router as played.
    const auto agreed = [&](tet::test::Node& router, std::uint64_t mac) {
        const auto* device = root.partial()->views()->device(mac);
        const auto& records = router.partial()->records();
        return device != nullptr && records.acked() == records.made() && device->admitted == records.made() &&
               device->view->actual() == router.partial()->local()->state();
    };
    for (const auto until = now + 60'000; !(agreed(box, box_mac) && agreed(c, c_mac)) && now < until;)
        run(now + 1000);

    require(agreed(box, box_mac) && agreed(c, c_mac), "the root's replay agrees with both routers");

    for (const auto& [node, mac] : nodes)
        require(node->error() == std::nullopt, "nobody failed");

    std::cout << "the routing game's rg_box routers passed\n";
}
