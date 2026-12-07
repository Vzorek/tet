#include "support/payloads.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include <array>
#include <filesystem>
#include <iostream>
#include <map>
#include <source_location>

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": routing game check failed\n";
        std::abort();
    }
}

/// Value `index` of owner `id`'s history on `node`, read by its class's layout (tet/docs/state-layout.md#packing).
std::uint32_t owner_value(const tet::test::Node& node, std::uint32_t id, std::size_t index) {
    return node.owner_game(id)->value(node.owner(id)->view(), index);
}

struct Flash {
    esp_partition_t journal{16 * 4096}, a{32 * 4096}, b{32 * 4096};

    tet::test::Node::Storage storage() {
        return {&journal, &a, &b};
    }
};

/// One router's process and links, as the setup tool would write its row.
struct RouterRow {
    std::uint64_t mac;
    std::uint32_t letter; ///< 0 = A
    std::uint32_t links;  ///< Bit mask of linked routers, bit 0 = A.
    std::uint32_t duration;
    std::map<std::string, std::uint32_t> recipe{}; ///< `inBlue`, `outPurple`, ...; absent keys are 0.
};

// Scalar field codes in the generated class: info sorted by name, then state sorted by name.
constexpr std::size_t blue = 19, busy = 20, completed = 21, crashes = 22, green = 24, purple = 28;

std::string card_written(const std::optional<std::string>& line) {
    require(line.has_value());
    const auto bar = line->find(" | ");
    require(bar != std::string::npos);
    return line->substr(bar + 3);
}

} // namespace

/**
 * A short round of the routing game under a full root: sources A (blue) and B (green) feed factory C (blue + green
 * into purple), which feeds destination D. Trucks carry cargo as the device adapter's card text, paying one unit of
 * duty per hop; a truck arriving over a missing link crashes. D completing its process wins the round, and the root's
 * replay of every router agrees with the routers.
 */
int main(int argc, char** argv) {
    require(argc == 2);
    const auto bytes = tet::test::read_package(argv[1], "routing");
    const auto package = tet::decode_package_index(bytes);
    require(package.required_root == tet::RootType::Full);

    const auto key = [&](const std::string& name) {
        for (const auto& entry : package.keys) {
            if (entry.name == name)
                return entry.key;
        }

        require(false);
        return std::uint32_t{0};
    };

    constexpr std::array<const char*, 8> colours{"Gray", "Blue", "Purple", "Pink", "Red", "Orange", "Yellow", "Green"};
    const auto row = [&](const RouterRow& router) {
        tet::Setup::Entry entry{.mac = router.mac};
        entry.values = {{.key = key("router"), .value = router.letter},
                        {.key = key("links"), .value = router.links},
                        {.key = key("duration"), .value = router.duration}};

        for (const auto* colour : colours) {
            for (const auto* side : {"in", "out"}) {
                const auto name = std::string(side) + colour;
                const auto found = router.recipe.find(name);
                entry.values.push_back({.key = key(name), .value = found == router.recipe.end() ? 0 : found->second});
            }
        }

        return entry;
    };

    // Links A-C, B-C, C-D. The kinds of process of the kscuk_25 example round (sources, a blue + green factory, a
    // destination), with a green source because that round has none and a destination fed by the factory.
    const tet::Setup setup{
        .name = "routing",
        .revision = 1,
        .game = package.name,
        .entries = {row({.mac = 21, .letter = 0, .links = 0b0100, .duration = 2, .recipe = {{"outBlue", 2}}}),
                    row({.mac = 22, .letter = 1, .links = 0b0100, .duration = 2, .recipe = {{"outGreen", 2}}}),
                    row({.mac = 23,
                         .letter = 2,
                         .links = 0b1011,
                         .duration = 2,
                         .recipe = {{"inBlue", 1}, {"inGreen", 1}, {"outPurple", 2}}}),
                    row({.mac = 24, .letter = 3, .links = 0b0100, .duration = 2, .recipe = {{"inPurple", 1}}})}};

    const auto directory = std::filesystem::temp_directory_path() / ("tet-routing-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    auto services = bayou::file_root_services(directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                          .total_arena_bytes = bayou::SessionGame::arena_bytes});
    Flash root_flash;
    std::array<Flash, 4> flash;
    tet::test::Node root(root_flash.storage(), 11, "laptop", "", tet::bayou::link_datagram_bytes, true, [] { return 7; },
                         tet::RootType::Full, services);
    std::array<std::unique_ptr<tet::test::Node>, 4> routers;

    for (std::size_t i = 0; i < routers.size(); ++i)
        routers[i] = std::make_unique<tet::test::Node>(flash[i].storage(), 21 + i, "generic", "router",
                                                       tet::bayou::link_datagram_bytes, false, [i] { return i; });

    auto& [a, b, c, d] = routers;
    const auto owner = [&](std::size_t router) { return tet::test::owner_of(root.device().state(), 21 + router); };

    // Every resident hears every other: the game's links are rules, not radio range.
    std::uint64_t now = 0;
    wire(root, [&](const auto& packet) {
        for (auto& router : routers)
            router->receive(11, packet, now);
    });

    for (std::size_t i = 0; i < routers.size(); ++i) {
        wire(*routers[i], [&, i](const auto& packet) {
            root.receive(21 + i, packet, now);

            for (std::size_t j = 0; j < routers.size(); ++j) {
                if (j != i)
                    routers[j]->receive(21 + i, packet, now);
            }
        });
    }

    const auto run = [&](std::uint64_t until) {
        for (; now < until; now += 100) {
            root.poll(now);

            for (auto& router : routers)
                router->poll(now);
        }
    };

    const auto setup_id = root.library().put(tet::encode(setup));
    root.library().put(bytes);
    const auto session_id = root.create_session(setup_id, 0);

    for (auto& router : routers) {
        router->library().put(bytes);
        router->library().put(tet::encode(setup));
        router->library().put(root.library().read(session_id));
    }

    run(1000);
    require(root.problem().empty());

    for (auto& router : routers)
        require(router->problem().empty() && router->status() == tet::test::Node::Status::Loaded);

    require(a->render(now) == "paused A source blue=0 idle done=0 | -");
    require(c->render(now) == "paused C factory blue=0 purple=0 green=0 idle done=0 | -");
    root.start(now);
    run(now + 1000);

    // Source A runs its process: start on one tick, finish once two seconds of game time have passed.
    require(a->input("tick", now) && owner_value(*a, owner(0), busy) == 1);
    require(!a->input("tick", now + 1000));
    run(now + 2000);
    require(a->input("tick", now) && owner_value(*a, owner(0), blue) == 2);

    // Truck 7 (blue) starts empty at A and loads both units.
    require(a->input("card 7 blue 0 -", now));
    require(card_written(a->render(now)) == "card 7 blue 2 A" && owner_value(*a, owner(0), blue) == 0);

    // Truck 8 (green) does the same at B.
    require(b->input("tick", now));
    run(now + 2000);
    require(b->input("tick", now) && b->input("card 8 green 0 -", now));
    require(card_written(b->render(now)) == "card 8 green 2 B");

    // At C each truck pays one unit of duty for the hop and unloads the rest. The cargo reaches the router's history
    // only as the recorded inputs of the unload: amount, card, previous router.
    require(c->input("card 7 blue 2 A", now) && card_written(c->render(now)) == "card 7 blue 0 C");
    require(c->input("card 8 green 2 B", now));
    require(owner_value(*c, owner(2), blue) == 1 && owner_value(*c, owner(2), green) == 1);
    // Inputs in name order at their widths (a u8 amount, a u16 card, a u8 router); the game is pausable, so the u32
    // after them is the event's creation time on the session clock.
    const auto& unloaded = c->owner(owner(2))->operation({.origin = 1, .sequence = 1})->payload;
    const auto created = bayou::load_value(unloaded, {.offset = 6, .width = 4});
    require(created > 0 &&
            unloaded == tet::test::event_payload<bayou::SessionGame::Payload>(12, {{1, 1}, {7, 2}, {0, 1}, {created}}));

    // Factory C turns blue + green into two purple.
    require(c->input("tick", now) && owner_value(*c, owner(2), blue) == 0);
    run(now + 2000);
    require(c->input("tick", now) && owner_value(*c, owner(2), purple) == 2);
    require(c->input("card 9 purple 0 -", now) && card_written(c->render(now)) == "card 9 purple 2 C");

    // Truck 10 claims to come from A, which has no link to D: it crashes and stays crashed.
    require(d->input("card 10 purple 1 A", now) && card_written(d->render(now)) == "card 10 purple crashed");
    require(!c->input("card 10 purple crashed", now) && owner_value(*d, owner(3), crashes) == 1);

    // Truck 9 delivers to destination D, whose completed process wins the round.
    require(d->input("card 9 purple 2 C", now) && owner_value(*d, owner(3), purple) == 1);
    require(d->input("tick", now));
    run(now + 2000);
    require(d->input("tick", now) && owner_value(*d, owner(3), completed) == 1);
    require(d->render(now) == "D destination purple=0 idle done=1 WON | card 9 purple 0 D");

    // The root replays every router's history to the same state and commits it. Every router's global fields are
    // published in the same budget, so the root's commits take longer than 50 s to reach every router.
    run(now + 60'000);

    for (std::size_t i = 0; i < routers.size(); ++i) {
        const auto* replayed = root.owner(owner(i));
        const auto* own = routers[i]->owner(owner(i));
        require(replayed && own && replayed->view() == own->view());
        require(replayed->progress().committed == own->progress().committed && replayed->progress().committed > 0);
    }

    require(owner_value(root, owner(3), completed) == 1);
    std::filesystem::remove_all(directory);
    std::cout << "routing game round passed\n";
}
