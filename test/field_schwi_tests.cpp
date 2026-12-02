// Whole games of flood-watch: 18 stations at ten places that cannot hear each other, and eight
// players whose badges are the only link. Players decide where to go by what their badge shows.
#include "support/walking_field.hpp"
#include "flood-watch/package.hpp"
#include <iostream>
#include <set>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Envelope;
using bricks::tet::Modification;
using bricks::tet::Node;
using bricks::tet::Timeline;
using Policy = bricks::tet::Package::PausedEvents;
using Board = WalkingField::Board;

enum : std::size_t { Camp, Mill, Ford, Island, Village, Quarry, Ridge, Tower, DamPlace, Lookout, PlaceCount };
enum : std::size_t { Root, Control, BridgeMill, BridgeFord, BridgeIsland, BridgeVillage, DepotRed, DepotBlue };
enum : std::size_t { RidgeRed = 8, RidgeBlue, TowerRed, TowerBlue, GaugeRising, GaugeCritical };
enum : std::size_t { DamRed = 14, DamBlue, Siren, Chest, FirstBadge };
constexpr std::size_t badges_per_team = 4;

std::vector<schwi::Position> places() {
    std::vector<schwi::Position> out;

    for (std::size_t i = 0; i < PlaceCount; ++i)
        out.push_back({.x = 70.0 * static_cast<double>(i % 5), .y = 70.0 * static_cast<double>(i / 5)});

    return out;
}

std::vector<BoardSpec> boards() {
    const char* const lamp = "example-button-lamp";
    const auto team = [](const char* name) { return std::pair<std::string, std::string>{"team", name}; };
    const auto site = [](const char* name) { return std::pair<std::string, std::string>{"site", name}; };

    std::vector<BoardSpec> out = {
        {.hardware = "example-root", .class_name = "", .choices = {}, .place = Camp},
        {.hardware = "example-button", .class_name = "control", .choices = {}, .place = Camp},
        {.hardware = lamp, .class_name = "bridge", .choices = {{"bridge", "camp-mill"}}, .place = Mill},
        {.hardware = lamp, .class_name = "bridge", .choices = {{"bridge", "mill-ford"}}, .place = Ford},
        {.hardware = lamp, .class_name = "bridge", .choices = {{"bridge", "mill-island"}}, .place = Island},
        {.hardware = lamp, .class_name = "bridge", .choices = {{"bridge", "ford-village"}}, .place = Village},
        {.hardware = lamp, .class_name = "depot", .choices = {team("red")}, .place = Quarry},
        {.hardware = lamp, .class_name = "depot", .choices = {team("blue")}, .place = Quarry},
        {.hardware = lamp, .class_name = "beacon", .choices = {team("red"), site("ridge")}, .place = Ridge},
        {.hardware = lamp, .class_name = "beacon", .choices = {team("blue"), site("ridge")}, .place = Ridge},
        {.hardware = lamp, .class_name = "beacon", .choices = {team("red"), site("tower")}, .place = Tower},
        {.hardware = lamp, .class_name = "beacon", .choices = {team("blue"), site("tower")}, .place = Tower},
        {.hardware = "example-button", .class_name = "gauge", .choices = {{"level", "rising"}}, .place = Ridge},
        {.hardware = "example-button", .class_name = "gauge", .choices = {{"level", "critical"}}, .place = Tower},
        {.hardware = "example-sign", .class_name = "dam", .choices = {team("red")}, .place = DamPlace},
        {.hardware = "example-sign", .class_name = "dam", .choices = {team("blue")}, .place = DamPlace},
        {.hardware = "example-lamp", .class_name = "siren", .choices = {}, .place = Village},
        {.hardware = "example-lock", .class_name = "chest", .choices = {}, .place = DamPlace},
    };

    for (const auto* name : {"red", "blue"}) {
        for (std::size_t i = 0; i < badges_per_team; ++i)
            out.push_back({.hardware = "example-badge",
                           .class_name = "badge",
                           .choices = {team(name)},
                           .place = Camp,
                           .carried = true});
    }

    return out;
}

/// The same boards with the teams swapped.
bricks::tet::Setup swapped(bricks::tet::Setup setup) {
    for (auto& entry : setup.entries) {
        for (auto& [name, value] : entry.choices) {
            if (name == "team")
                value = value == "red" ? "blue" : "red";
        }
    }

    ++setup.revision;
    return setup;
}

std::vector<std::uint8_t> package(Policy policy) {
    std::vector<std::uint8_t> out(std::begin(flood_watch_package::package), std::end(flood_watch_package::package));
    out[2 + 2 + std::string("flood-watch").size() + 4] = static_cast<std::uint8_t>(policy);
    return out;
}

/**
 * @brief The rules of the game, written again without LVars, from events alone.
 */
struct Model {
    struct Team {
        std::set<std::uint64_t> beacons;
        std::map<std::uint64_t, std::uint64_t> sandbags; ///< By writer.
        std::map<std::uint64_t, std::uint64_t> ranks;

        bool operator==(const Team&) const = default;

        bool filled() const {
            std::uint64_t sum = 0;

            for (const auto& [writer, amount] : sandbags)
                sum += amount;

            return sum >= 8;
        }

        bool lit() const {
            return beacons.size() == 2;
        }

        bool trained() const {
            return std::ranges::count_if(ranks, [](const auto& entry) { return entry.second >= 2; }) >= 2;
        }
    };

    Team blue, red;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> links;
    bool warned = false;
    std::int64_t water = 0;

    void apply(const Modification& m) {
        auto& team = m.field < 3 ? blue : red;

        switch (m.field) {
        case 0:
        case 3:
            team.beacons.insert(m.value);
            break;

        case 1:
        case 4:
            if (m.kind == Modification::Kind::Add)
                team.sandbags[m.writer] += m.value;
            else
                team.sandbags[m.writer] = std::max(team.sandbags[m.writer], m.value);

            break;

        case 2:
        case 5:
            team.ranks[m.writer] = std::max(team.ranks[m.writer], m.value);
            break;

        case 6:
            links.emplace_back(m.value >> 16, m.value & 0xFFFF);
            break;

        case 7:
            warned = true;
            break;

        case 8:
            water = std::max(water, std::bit_cast<std::int64_t>(m.value));
            break;

        default:
            require(false, "unknown field");
        }
    }

    /// Places that can be reached from a place.
    std::set<std::uint64_t> reachable(std::uint64_t from) const {
        std::set<std::uint64_t> out{from};

        for (std::size_t round = 0; round < 5; ++round) {
            for (const auto& [a, b] : links) {
                if (out.contains(a) || out.contains(b)) {
                    out.insert(a);
                    out.insert(b);
                }
            }
        }

        return out;
    }

    /// Camp is place 0 and the village place 4 of the network.
    bool route() const {
        return reachable(0).contains(4);
    }

    /// Exactly the same state, whatever it was made of.
    bool equals(const Model& other) const {
        for (std::uint64_t place = 0; place < 5; ++place) {
            if (reachable(place) != other.reachable(place))
                return false;
        }

        return blue == other.blue && red == other.red && warned == other.warned && water == other.water;
    }

    bool sealed(const Team& team) const {
        return team.filled() && team.lit() && water >= 2;
    }

    bool evacuated() const {
        return route() && warned && red.trained() && blue.trained();
    }

    bool saved() const {
        return sealed(red) && sealed(blue) && evacuated();
    }

    std::string shows(const bricks::tet::Setup::Entry& entry, bool paused) const {
        const auto boolean = [](bool value) { return value ? std::string("true") : std::string("false"); };
        std::string choice;

        for (const auto& [name, value] : entry.choices)
            choice += value;

        const auto& team = choice.starts_with("red") ? red : blue;

        if (entry.class_name == "bridge")
            return R"({"lampOn":)" + boolean(route()) + "}";

        if (entry.class_name == "depot")
            return R"({"lampOn":)" + boolean(team.filled()) + "}";

        if (entry.class_name == "beacon")
            return R"({"lampOn":)" + boolean(team.beacons.contains(choice.ends_with("ridge") ? 0 : 1)) + "}";

        if (entry.class_name == "dam")
            return R"({"text":")" + std::string(paused ? "PAUSED" : sealed(team) ? "SEALED" : "OPEN") + R"("})";

        if (entry.class_name == "siren")
            return R"({"lampOn":)" + boolean(!evacuated()) + "}";

        if (entry.class_name == "chest")
            return R"({"unlocked":)" + boolean(saved()) + "}";

        if (entry.class_name == "badge")
            return R"({"sandbags":)" + boolean(team.filled()) + R"(,"beacons":)" + boolean(team.lit()) +
                   R"(,"trained":)" + boolean(team.trained()) + R"(,"route":)" + boolean(route()) + R"(,"water":)" +
                   boolean(water >= 2) + R"(,"warned":)" + boolean(warned) + R"(,"saved":)" + boolean(saved()) +
                   R"(,"paused":)" + boolean(paused) + "}";

        return "{}";
    }
};

/// A game being played: what players do and what is checked all the time.
struct Game {
    WalkingField field;
    Policy policy;
    bricks::tet::Setup setup;
    std::size_t presses = 0, accepted = 0;
    std::map<std::size_t, int> lookouts; ///< Visits by player.

    /// What a badge last showed, and the register it knew then.
    struct Shown {
        std::uint64_t seq = 0;
        std::string text;
    };
    std::map<std::size_t, Shown> shown;

    Game(std::uint64_t seed, double loss, Policy p)
        : field(seed, loss, boards(), places()), policy(p), setup(field.setup("evening", 1, "flood-watch")) {
        field.arrived = [this](std::size_t player, std::size_t place) { act_at(player, place); };
        field.choose = [this](std::size_t player) { return decide(player); };
        field.checked = [this](Board& b) { check_badge(b); };
    }

    std::string team(std::size_t board) const {
        const auto* entry = setup.find(WalkingField::mac(board));
        return entry->choices.front().second;
    }

    void use(std::size_t board, std::string event) {
        const auto delay = std::chrono::milliseconds{500 + field.random() % 3500};
        field.later(board, delay, [this, event](Node& n, std::uint64_t local) {
            ++presses;
            accepted += n.input(event, local);
        });
    }

    /// Players use what they find, if it is theirs.
    void act_at(std::size_t player, std::size_t place) {
        for (std::size_t i = Control + 1; i < FirstBadge; ++i) {
            const auto& spec = field.specs[i];
            const auto& type = spec.class_name;
            const bool shared = type == "bridge" || type == "gauge";
            const bool own = (type == "depot" || type == "beacon") && team(i) == team(player);

            if (spec.place == place && (shared || own))
                use(i, "buttonPressed");
        }

        if (place == Lookout)
            use(player, lookouts[player]++ == 0 ? "key1Pressed" : "key2Pressed");
    }

    static bool has(const std::string& text, const char* name) {
        return text.find("\"" + std::string(name) + "\":true") != std::string::npos;
    }

    /// Where a player would like to go, by what the badge shows alone.
    std::vector<double> decide(std::size_t player) {
        const auto badge = field.node(player).render();
        std::vector<double> weights(PlaceCount, 0.3);
        weights[Camp] = 1;

        if (!badge || has(*badge, "paused")) {
            weights[Camp] = 2;
            weights[Mill] = weights[Quarry] = weights[Village] = weights[Lookout] = 1;
            return weights;
        }

        if (!has(*badge, "sandbags"))
            weights[Quarry] += 4;

        if (!has(*badge, "beacons"))
            weights[Ridge] += 2, weights[Tower] += 2;

        if (!has(*badge, "trained"))
            weights[Lookout] += 3;

        if (!has(*badge, "route"))
            weights[Mill] += 1.5, weights[Ford] += 1.5, weights[Village] += 1.5, weights[Island] += 0.5;

        if (!has(*badge, "water"))
            weights[Tower] += 2;

        return weights;
    }

    /// Goals once reached stay reached, through restarts too, unless a newer register says otherwise.
    void check_badge(Board& b) {
        if (!b.spec.carried)
            return;

        const auto seq = b.node->device().state().seq;
        const auto text = b.node->render().value_or("");
        auto& last = shown[b.index];

        if (seq == last.seq) {
            for (const auto* goal : {"sandbags", "beacons", "trained", "route", "water", "warned", "saved"})
                require(!has(last.text, goal) || has(text, goal), "a goal must not be lost");
        }

        last = {.seq = seq, .text = text};
    }

    std::uint64_t session() {
        return field.node(Root).device().state().session;
    }

    void create(const bricks::tet::Setup& next) {
        setup = next;
        field.act(Root, [&](Node& n, std::uint64_t local) {
            n.library().put(package(policy));
            n.create_session(n.library().put(encode(next)), local);
        });
    }

    void start() {
        field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    }

    void pause() {
        field.act(Root, [](Node& n, std::uint64_t local) { n.pause(local); });
    }

    /// Walk until every board has loaded the current session.
    std::chrono::milliseconds distribute(std::chrono::minutes limit) {
        const auto began = field.now;
        const auto id = session();
        const auto ready = [&](Node& n) { return n.device().state().session == id && n.device().runner(); };

        while (field.count(ready) < field.size() - 1) {
            require(field.now - began < limit, "players must carry the game to every station");
            field.pass(5s);
        }

        return field.now - began;
    }

    /// Play on for a while. Sometimes a board other than the root restarts.
    void play(std::chrono::milliseconds duration, bool restarts) {
        for (const auto end = field.now + duration; field.now < end;) {
            field.pass(std::chrono::seconds{5 + field.random() % 10});

            if (restarts && field.random() % 2 == 0)
                field.restart(Control + field.random() % (field.size() - Control));
        }
    }

    bool everyone_saved() {
        for (std::size_t i = FirstBadge; i < field.size(); ++i) {
            if (!has(field.node(i).render().value_or(""), "saved"))
                return false;
        }

        return true;
    }

    /// Everyone meets, and then all boards must agree with each other and with the rules.
    Model settle() {
        field.gather();
        field.pass(30s);

        const auto& state = field.node(Root).device().state();
        const auto& reference = *field.node(Control).device().runner();
        const bool discards = policy == Policy::Discard;
        Model model;

        for (const auto& bytes : field.node(Control).device().journal().records()) {
            const auto record = bricks::tet::decode(bytes);
            require(record.run == state.run, "no event of another run is left");

            if (record.kind == Envelope::Kind::Modifications && (!discards || state.timeline.running_at(record.time))) {
                for (const auto& m : record.modifications)
                    model.apply(m);
            }
        }

        for (std::size_t i = Control; i < field.size(); ++i) {
            auto& device = field.node(i).device();
            require(device.runner() && device.state() == state, "every board follows the register");
            require(device.runner()->_seen == reference._seen, "every event reaches every board");

            const auto* entry = setup.find(WalkingField::mac(i));
            require(field.node(i).render() == model.shows(*entry, !state.timeline.running()),
                    "every board shows what the rules say");

            // A display shows only goals, so compare the whole state as well.
            device.runner()->checkpoint();
            const auto records = device.journal().records();
            Model held;

            for (const auto& m : bricks::tet::decode(records.back()).modifications)
                held.apply(m);

            require(held.equals(model), "every board holds exactly the state that counts");
        }

        return model;
    }

    std::size_t events() {
        return field.node(Control).device().runner()->_seen.size();
    }

    std::size_t discarded() {
        const auto& timeline = field.node(Root).device().state().timeline;
        std::size_t out = 0;

        for (const auto& bytes : field.node(Control).device().journal().records())
            out += bricks::tet::decode(bytes).kind == Envelope::Kind::Modifications &&
                   !timeline.running_at(bricks::tet::decode(bytes).time);

        return out;
    }

    std::string minutes(std::chrono::milliseconds time) const {
        return std::to_string(time.count() / 60000) + " min " + std::to_string(time.count() / 1000 % 60) + " s";
    }
};

/// From blank boards to the open chest, with pauses, restarts and a lossy radio.
void whole_game(std::uint64_t seed, double loss, bool restarts, Policy policy) {
    Game game(seed, loss, policy);
    game.field.walk(120min);
    game.create(game.setup);
    const auto distribution = game.distribute(30min);
    require(game.accepted == 0, "nothing counts before the start");

    game.start();
    game.play(120s, restarts);
    game.field.act(Control, [&](Node& n, std::uint64_t local) {
        ++game.presses;
        game.accepted += n.input("buttonPressed", local);
    });
    game.play(60s, restarts);
    game.pause();
    game.play(120s, restarts);
    game.start();

    const auto began = game.field.now;

    while (!game.everyone_saved()) {
        require(game.field.now - began < 60min, "the players must win");
        game.play(20s, restarts);
    }

    const auto won = game.field.now - began;
    const auto model = game.settle();
    require(model.saved(), "the chest is open");
    require(game.events() == game.accepted, "no accepted event is lost");
    require(game.accepted < game.presses, "some presses come too early or during a pause");
    std::cout << "seed " << seed << ", loss " << loss << (restarts ? ", restarts" : "")
              << (policy == Policy::Keep ? ", keep" : ", discard") << ": distributed in " << game.minutes(distribution)
              << ", won " << game.minutes(won) << " after the second start, " << game.accepted << " events of "
              << game.presses << " presses, " << game.discarded() << " in pauses, worst clock "
              << game.field.worst_clock << " ms\n";
}

/// The root restarts in the middle: the game pauses, nothing is lost, and play goes on after a start.
void root_restart(std::uint64_t seed) {
    Game game(seed, 0.2, Policy::Discard);
    game.field.walk(120min);
    game.create(game.setup);
    game.distribute(30min);
    game.start();
    game.play(240s, false);

    const auto run = game.field.node(Root).device().state().run;
    game.field.restart(Root);
    game.field.pass(5s);
    require(!game.field.node(Root).device().state().timeline.running(), "the root's restart pauses the game");
    game.play(60s, false);
    require(game.field.node(Root).device().state().run == run, "and keeps the run");
    game.start();
    game.play(240s, true);

    game.settle();
    require(game.events() == game.accepted, "no accepted event is lost");
    require(game.field.node(Root).device().state().timeline._boundaries.size() == 3, "start, pause by restart, start");
    std::cout << "root restart: " << game.accepted << " events, " << game.discarded() << " in pauses\n";
}

/// A second session, with swapped teams, replaces the first one while players are all over the field.
void next_session(std::uint64_t seed) {
    Game game(seed, 0.2, Policy::Discard);
    game.field.walk(120min);
    game.create(game.setup);
    game.distribute(30min);
    game.start();

    for (int round = 0; game.accepted < 3; ++round) {
        require(round < 20, "the first session is played");
        game.play(60s, true);
    }

    const auto first = game.accepted;

    game.pause();
    const auto old_run = game.field.node(Root).device().state().run;
    game.create(swapped(game.setup));
    game.shown.clear();
    game.lookouts.clear();
    const auto distribution = game.distribute(30min);
    require(game.field.node(Root).device().state().run != old_run, "a new session is a new run");

    game.accepted = 0;
    game.start();
    game.play(300s, true);
    game.settle();
    require(game.accepted > 0 && game.events() == game.accepted, "only events of the new session count");
    std::cout << "next session: " << first << " events in the first, known everywhere after "
              << game.minutes(distribution) << ", " << game.accepted << " events in the second\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        for (std::uint64_t seed = 1; seed <= std::stoull(argv[1]); ++seed) {
            whole_game(seed, 0.25, true, seed % 2 == 0 ? Policy::Keep : Policy::Discard);
            root_restart(seed);
            next_session(seed);
        }

        return 0;
    }

    whole_game(1, 0.0, false, Policy::Discard);
    whole_game(2, 0.3, true, Policy::Discard);
    whole_game(3, 0.3, true, Policy::Keep);
    root_restart(4);
    next_session(5);
    std::cout << "Field tests passed\n";
}
