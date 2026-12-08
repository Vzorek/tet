#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/node.hpp"
#include "support/fake_card.hpp"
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

/// One router's process and links, as the setup tool would write its row; absent keys are 0, absent links its own.
struct RouterRow {
    std::uint64_t mac;
    std::uint32_t letter; ///< 0 = A
    std::array<std::uint32_t, 2> links;
    std::map<std::string, std::uint32_t> recipe{}; ///< `in1`, `in1Amount`, `out`, ...; colours 1 = gray to 8 = green.
};

// Field indexes in the generated classes: info sorted by name, then state sorted by name.
constexpr std::size_t busy = 4, completed = 5, stock1 = 14, stock2 = 15, stock_out = 16;
constexpr std::size_t crashed = 1, load = 4;
constexpr std::uint32_t blue = 2, purple = 3, green = 8;

/// A truck's visit log, oldest first: its ring of eight 5-bit router numbers at byte 6 (tet/docs/state-layout.md).
std::vector<std::uint32_t> visits(const bayou::CardImage::Slot& slot) {
    const bayou::ContainerLayout ring{.capacity = 8, .bits = 5, .offset = 6, .max = 25};
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < bayou::container::size(slot.state, ring); ++i)
        out.push_back(static_cast<std::uint32_t>(bayou::container::element(slot.state, ring, i)));

    return out;
}

} // namespace

/**
 * A short round of the routing game under a full root: sources A (blue) and B (green) feed factory C (blue + green
 * into purple), which feeds destination D. Trucks are guests: their cargo and visit log are on their cards, a router
 * runs their events in a visit and takes the handover as they leave. A hop costs one unit of duty; a truck arriving
 * over a missing link crashes. D completing its process wins the round, the cargo is conserved, and the root's replay
 * of every router agrees with the routers.
 */
int main(int argc, char** argv) {
    using Outcome = bayou::Host::Visit::Outcome;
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

    const auto row = [&](const RouterRow& router) {
        tet::Setup::Entry entry{.mac = router.mac};
        entry.values = {{.key = key("router"), .value = router.letter}, {.key = key("duration"), .value = 2}};

        for (std::size_t i = 0; i < 2; ++i)
            entry.values.push_back({.key = key("link" + std::to_string(i + 1)), .value = router.links[i]});

        for (const auto* name : {"in1", "in1Amount", "in2", "in2Amount", "out", "outAmount"}) {
            const auto found = router.recipe.find(name);
            entry.values.push_back({.key = key(name), .value = found == router.recipe.end() ? 0 : found->second});
        }

        return entry;
    };

    // Trucks 7 (blue), 8 (green), 9 and 10 (purple) on NTAG213 cards.
    std::map<std::uint16_t, tet::test::FakeCard> cards;
    std::vector<tet::Setup::Card> card_rows;

    for (const auto& [serial, colour] : {std::pair{7, blue}, {8, green}, {9, purple}, {10, purple}}) {
        const auto& card = cards.try_emplace(serial, serial, 45).first->second;
        card_rows.push_back({.match = tet::Setup::Card::uid_match,
                             .uid = card.id(),
                             .class_name = "truck",
                             .values = {{.key = key("colour"), .value = colour}}});
    }

    // Links A-C, B-C, C-D, each listed at the router a truck arrives at: C lists A and B, D lists C. The kinds of
    // process of the kscuk_25 example round (sources, a blue + green factory, a destination), with a green source
    // because that round has none and a destination fed by the factory.
    const tet::Setup setup{
        .name = "routing",
        .revision = 1,
        .game = package.name,
        .entries = {row({.mac = 21, .letter = 0, .links = {2, 0}, .recipe = {{"out", blue}, {"outAmount", 2}}}),
                    row({.mac = 22, .letter = 1, .links = {2, 1}, .recipe = {{"out", green}, {"outAmount", 2}}}),
                    row({.mac = 23,
                         .letter = 2,
                         .links = {0, 1},
                         .recipe = {{"in1", blue},
                                    {"in1Amount", 1},
                                    {"in2", green},
                                    {"in2Amount", 1},
                                    {"out", purple},
                                    {"outAmount", 2}}}),
                    row({.mac = 24, .letter = 3, .links = {2, 3}, .recipe = {{"in1", purple}, {"in1Amount", 1}}})},
        .cards = card_rows};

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
    const auto value = [&](std::size_t router, std::size_t index) {
        return owner_value(*routers[router], owner(router), index);
    };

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

    // A tap as the reader runs it (truck-generic.ts): the first arrival that applies, the unloads, then loads while
    // one applies. The router's onLeave settles each committed visit's handover, the last at the next poll.
    std::uint32_t duty = 0;
    std::map<std::uint16_t, bayou::CardImage::Slot> last; ///< Each card's state after its last committed visit.
    const auto tap = [&](tet::test::Node& router, std::uint16_t serial) {
        auto& card = cards.at(serial);
        auto& slot = last[serial];
        const auto visit = [&](const char* input) {
            const auto result = router.visit(card, input, now);
            if (result.outcome == Outcome::Committed)
                slot = result.slot;

            return result.outcome == Outcome::Committed;
        };

        for (const auto* arrival : {"first", "hop1", "hop2", "crash"}) {
            const auto before = slot.state[load];
            if (visit(arrival)) {
                duty += std::string_view(arrival).starts_with("hop") && before > 0;
                break;
            }
        }

        visit("unload1");
        visit("unload2");
        while (visit("load")) {
        }

        run(now + 200);
        return slot;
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

    require(a->render(now) == "paused A source blue=0 idle done=0");
    require(c->render(now) == "paused C factory blue=0 green=0 purple=0 idle done=0");
    root.start(now);
    run(now + 1000);

    // Source A runs its process: start on one tick, finish once two seconds of game time have passed.
    require(a->input("tick", now) && value(0, busy) == 1);
    require(!a->input("tick", now + 1000));
    run(now + 2000);
    require(a->input("tick", now) && value(0, stock_out) == 2);

    // Truck 7 (blue) starts empty at A and loads both units, one a visit; A's onLeave gives them up.
    auto seven = tap(*a, 7);
    require(seven.state[load] == 2 && visits(seven) == std::vector<std::uint32_t>{0} && value(0, stock_out) == 0);

    // Truck 8 (green) does the same at B.
    require(b->input("tick", now));
    run(now + 2000);
    require(b->input("tick", now) && tap(*b, 8).state[load] == 2);

    // At C each truck pays one unit of duty for the hop and unloads the rest into the input of its colour.
    seven = tap(*c, 7);
    require(seven.state[load] == 0 && visits(seven) == std::vector<std::uint32_t>{0, 2});
    require(tap(*c, 8).state[load] == 0 && value(2, stock1) == 1 && value(2, stock2) == 1);

    // Factory C turns blue + green into two purple, which truck 9 loads.
    require(c->input("tick", now) && value(2, stock1) == 0);
    run(now + 2000);
    require(c->input("tick", now) && value(2, stock_out) == 2);
    require(tap(*c, 9).state[load] == 2);

    // Truck 10 comes from A, which has no link to D: it crashes and stays crashed.
    tap(*a, 10);
    require(tap(*d, 10).state[crashed] == 1);
    require(c->visit(cards.at(10), "first", now).outcome == Outcome::NoEvent);

    // Truck 9 delivers to destination D, whose completed process wins the round.
    require(tap(*d, 9).state[load] == 0 && value(3, stock1) == 1);
    require(d->input("tick", now));
    run(now + 2000);
    require(d->input("tick", now) && value(3, completed) == 1);
    require(d->render(now) == "D destination purple=0 idle done=1 WON");

    // Truck 7 shuttles between C and A: its ring keeps its last eight routers.
    for (int hop = 0; hop < 8; ++hop)
        seven = tap(hop % 2 ? *c : *a, 7);

    require(visits(seven) == std::vector<std::uint32_t>{0, 2, 0, 2, 0, 2, 0, 2});

    // Cargo is conserved: what the processes made is in storage, on cards, paid as duty, or consumed.
    std::uint32_t stored = 0;
    for (std::size_t i = 0; i < routers.size(); ++i)
        stored += value(i, stock1) + value(i, stock2) + value(i, stock_out);

    std::uint32_t carried = 0;
    for (const auto& [serial, slot] : last)
        carried += slot.state[load];

    const auto made = 2 * (value(0, completed) + value(1, completed) + value(2, completed));
    const auto consumed = 2 * value(2, completed) + value(3, completed);
    require(made == 6 && stored + carried + duty + consumed == made);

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
