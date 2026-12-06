// JsGame in the partial-root runtime (package ABI 2), run on the golden package the TypeScript build pins
// (tet/ts/test/partial-package.test.ts). See tet/docs/partial-root-games.md, step 4.

#include "support/payloads.hpp"
#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/library.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
using bricks::tet::PackageIndex;
using Game = bayou::SessionGame;
using Entry = Game::Entry;
using Outcome = Game::Outcome;
using Bytes = std::vector<std::uint8_t>;
using bricks::tet::test::bytes;

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": partial JS check failed\n";
        std::abort();
    }
}

bool throws(const std::function<void()>& run) {
    try {
        run();
    } catch (const std::exception&) {
        return true;
    }

    return false;
}

std::vector<std::uint8_t> read_hex(const std::string& path) {
    std::ifstream input(path);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    std::vector<std::uint8_t> out;

    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        if (text[i] == '\n')
            break;

        out.push_back(static_cast<std::uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
    }

    return out;
}

Bytes copy(std::span<const std::uint8_t> span) {
    return {span.begin(), span.end()};
}

// The golden package's codes: fnv1a32("tet.setup:team") | 0x80000000, and field codes (class × 65536 + field).
constexpr std::uint32_t team_key = 0xdd0e9ae0;
constexpr std::uint32_t carrying = 65538, best = 131073, points = 131075, picks = 65541;

// Player state words: info team, then carrying, cheer, finished, celebrate's due time (name order), then its own LVar
// components: best, points at slots 0 and 1, picks.
enum PlayerWord : std::size_t { Team, Carrying, Cheer, Finished, CelebrateDue, Best, PointsRed, PointsBlue, Picks };
// Referee state words: open, then its component of points at slots 0 and 1 (it never contributes to best).
enum RefereeWord : std::size_t { Open, RefereeRed, RefereeBlue };

// Event codes in name order, as the event translation function (the `adapter` export) returns them; request and
// timeline event types in declaration order.
constexpr std::uint32_t celebrate = 1, claim = 2, pick = 3, score = 4, award = 1;
constexpr std::uint32_t claim_request = 1, bonus = 1, won = 2;

/// What a resident has heard: LVar values and its neighbours' carrying.
struct Heard final : bayou::Reads {
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> lvars;
    std::uint32_t neighbours = 0;

    std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
        const auto found = lvars.find({code, slot});
        return found == lvars.end() ? 0 : found->second;
    }

    std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code) const override {
        require(aggregate == bayou::Observation::NeighborhoodSum && code == carrying);
        return neighbours;
    }
};

struct Emitted final : bayou::Effects {
    struct Message {
        std::uint32_t type;
        Bytes data;
        bool operator==(const Message&) const = default;
    };

    std::vector<Message> requests;
    std::vector<Message> timeline_events;
    std::vector<std::array<std::uint32_t, 3>> reads;

    void request(std::uint32_t type, std::span<const std::uint8_t> data) override {
        requests.push_back({type, copy(data)});
    }

    void push_timeline_event(std::uint32_t type, std::span<const std::uint8_t> data) override {
        timeline_events.push_back({type, copy(data)});
    }

    void read(std::uint32_t code, std::uint32_t slot, std::uint32_t value) override {
        reads.push_back({code, slot, value});
    }
};

struct Golden {
    bricks::tet::Library& library;
    std::uint64_t id;
    bricks::tet::PackageIndex index;

    std::unique_ptr<Game> load(const std::string& name) const {
        const auto class_index = *index.find_class(name);
        return bayou::load_class<Game>(index, library.package_code(id), class_index,
                                       index.adapter_range(class_index, "generic"), Game::arena_bytes);
    }
};

Golden store(bricks::tet::Library& library, std::span<const std::uint8_t> bytes) {
    const auto id = library.put(bytes);
    return {.library = library, .id = id, .index = bricks::tet::decode_package_index(library.package_source(id))};
}

/// The package says ABI 2, and each class's logic declared it; the class layout is the build's.
void layout(const Golden& golden) {
    require(golden.index.execution == PackageIndex::Execution::Partial && !golden.index.allow_pause);

    const auto player = golden.load("player");
    const auto referee = golden.load("referee");
    require(player->abi() == 2 && referee->abi() == 2);
    require(player->field_count() == 5 && player->component_count() == 4);
    require(referee->field_count() == 1 && referee->component_count() == 2);

    const auto component = [](const Game& game, std::size_t index) { return game.component(index); };
    require(component(*player, 0).code == best && component(*player, 0).kind == bayou::LvarKind::Max);
    require(component(*player, 1).code == points && component(*player, 1).slot == 0 &&
            component(*player, 2).code == points && component(*player, 2).slot == 1 &&
            component(*player, 2).kind == bayou::LvarKind::Keyed);
    require(component(*player, 3).code == picks && component(*player, 3).kind == bayou::LvarKind::Counter);
    require(component(*referee, 0).code == points && component(*referee, 1).slot == 1);
    require(throws([&] { player->component(4); }));

    // Only the player reacts, and only to won; only the referee has a rule, for claim.
    require(player->reacts(won) && !player->reacts(bonus) && !referee->reacts(won));
    require(referee->rules(claim_request) && !player->rules(claim_request) && !referee->rules(2));

    // Data bytes for frame decoders: every class knows every timeline event; the rule or the sender knows a request.
    require(player->data_bytes(Entry::Reaction, bonus) == 1u && player->data_bytes(Entry::Reaction, won) == 5u &&
            referee->data_bytes(Entry::Reaction, won) == 5u && !player->data_bytes(Entry::Reaction, 3));
    require(player->data_bytes(Entry::Request, claim_request) == 1u &&
            referee->data_bytes(Entry::Request, claim_request) == 1u && !referee->data_bytes(Entry::Request, 2));
}

void player_events(const Golden& golden) {
    const auto owned = golden.load("player");
    auto& game = *owned;
    const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}};
    auto state = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 42, .row = row});
    require(game.value(state, Team) == 1 && game.value(state, Finished) == 0 && game.value(state, Best) == 0 &&
            game.value(state, PointsBlue) == 0 && game.value(state, Picks) == 0);
    require(game.render(state, false, {}) == "finished 0");

    std::array<std::uint8_t, Game::max_record_bytes> buffer{};
    const Game::RecordBytes out(buffer);
    Heard heard;
    heard.lvars[{points, 1}] = 4;

    // The event translation function gives an event its inputs; the device records its reads after them: the
    // neighbours' carrying, then the points of its own team (slot from info field team).
    heard.neighbours = 0;
    auto made = game.input("score", state, {.now = 10, .game = 10}, heard, out);
    require(made && made->entry == Entry::Event && made->code == score && made->values.size() == 10 && copy(made->values) == bytes({{120, 2}, {0}, {4}}));

    // Its guard reads the recorded sum: nobody near carries, so the event is refused and nothing changes.
    Emitted emitted;
    const auto before = state;
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Refused && state == before);

    heard.neighbours = 1;
    made = game.input("score", state, {.now = 20, .game = 20}, heard, out);
    require(made && copy(made->values) == bytes({{120, 2}, {1}, {4}}));
    const Bytes recorded = copy(made->values);
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, PointsBlue) == 1 && game.value(state, PointsRed) == 0 && game.value(state, Best) == 120);

    // Replay runs the recorded values, never the event translation function: what the resident heard since does not
    // matter.
    heard.neighbours = 0;
    auto replayed = before;
    require(game.execute(replayed, {.entry = Entry::Event, .code = score, .values = recorded}, {}, heard, emitted) ==
                Outcome::Applied &&
            replayed == state);

    // The event translation function cannot supply the values the device records, nor a wrong number of bytes on replay.
    require(throws([&] { game.input("forge", state, {.now = 30, .game = 30}, heard, out); }));
    require(!game.input("idle", state, {.now = 30, .game = 30}, heard, out));
    const auto short_words = bytes({{120, 2}, {1}});
    require(game.execute(state, {.entry = Entry::Event, .code = score, .values = short_words}, {}, heard, emitted) ==
            Outcome::Refused);
    const auto out_of_range = bytes({{301, 2}, {1}, {4}});
    require(game.execute(state, {.entry = Entry::Event, .code = score, .values = out_of_range}, {}, heard, emitted) ==
            Outcome::Refused);

    // A contribution that would overflow its component fails the event and leaves the state as it was.
    auto full = state;
    game.assign(full, PointsBlue, 0xffffffffu);
    const auto kept = full;
    require(game.execute(full, {.entry = Entry::Event, .code = score, .values = recorded}, {}, heard, emitted) ==
                Outcome::Failed &&
            full == kept);

    // A local GCounter is the class's own component; a neighborhood field is set like a local one.
    made = game.input("pick", state, {.now = 40, .game = 40}, heard, out);
    require(made && made->code == pick && made->values.empty());
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, Carrying) == 1 && game.value(state, Picks) == 1);

    // claim's guard is an LVar threshold: no payload word, a read through Reads that Effects is told about.
    made = game.input("claim", state, {.now = 50, .game = 50}, heard, out);
    require(made && made->code == claim && made->values.empty());
    emitted = {};
    heard.lvars[{points, 1}] = 9;
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Refused && emitted.requests.empty());
    require(emitted.reads == std::vector{std::array{points, 1u, 9u}});
    heard.lvars[{points, 1}] = 10;
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Applied);
    require(emitted.requests == std::vector{Emitted::Message{claim_request, {1}}});

    // The Bayou entry points do not take a partial-root class's events: their payloads cannot hold its records.
    require(throws([&] { game.input("claim", state, {.now = 60, .game = 60}); }));
}

void reactions_and_schedules(const Golden& golden) {
    const auto owned = golden.load("player");
    auto& game = *owned;
    const std::array row{bayou::SetupEntry{.key = team_key, .value = 0}};
    auto state = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 42, .row = row});
    std::array<std::uint8_t, Game::max_record_bytes> buffer{};
    const Game::RecordBytes out(buffer);
    Heard heard;
    Emitted emitted;

    // won's data in capture-name order: tally (two u16s), team (a u8); the device appends the game time it applied it at.
    const auto data = bytes({{7, 2}, {300, 2}, {1, 1}});
    require(!game.reaction(bonus, std::array<std::uint8_t, 1>{0}, 5000, out));
    require(!game.reaction(won, std::span(data).first(4), 5000, out));
    const auto reacted = game.reaction(won, data, 5000, out);
    require(reacted && reacted->entry == Entry::Reaction && reacted->code == won &&
            copy(reacted->values) == bytes({{7, 2}, {300, 2}, {1, 1}, {5000}}));
    require(game.execute(state, *reacted, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, Finished) == 1 && game.value(state, CelebrateDue) == 6000);

    // The schedule counts from the game time recorded in the reaction, so the celebration is due at 6000.
    require(!game.due(state, 5999, heard, out));
    const auto due = game.due(state, 6000, heard, out);
    require(due && due->entry == Entry::Event && due->code == celebrate && copy(due->values) == bytes({{6000}}));
    require(game.execute(state, *due, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, Cheer) == 1 && game.value(state, CelebrateDue) == 0 &&
            !game.due(state, 7000, heard, out));

    // A timeline event outside its declared data is refused when run.
    auto other = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 42, .row = row});
    const auto wrong = bytes({{7, 2}, {2000, 2}, {1, 1}});
    const auto refused = game.reaction(won, wrong, 5000, out);
    require(refused && game.execute(other, *refused, {}, heard, emitted) == Outcome::Refused &&
            game.value(other, Finished) == 0);
}

void referee_rules(const Golden& golden) {
    const auto owned = golden.load("referee");
    auto& game = *owned;
    auto state = game.initial({.mac = {9, 9, 9, 9, 9, 9}, .run_seed = 42});
    require(game.value(state, Open) == 1 && game.value(state, RefereeRed) == 0 && game.value(state, RefereeBlue) == 0);
    Heard heard;
    heard.lvars[{points, 1}] = 12;

    // The rule for claim reads root state, the request's data and the joined LVar, and emits won with its data.
    const std::array<std::uint8_t, 1> blue{1};
    Emitted emitted;
    require(game.execute(state, {.entry = Entry::Request, .code = claim_request, .values = blue}, {}, heard, emitted) ==
            Outcome::Applied);
    require(game.value(state, Open) == 0);
    require(emitted.timeline_events == std::vector{Emitted::Message{won, bytes({{7, 2}, {300, 2}, {1, 1}})}});
    require(emitted.reads == std::vector{std::array{points, 1u, 12u}});

    // A second claim finds the game closed: refused, nothing emitted, and its guard never read the LVar.
    emitted = {};
    require(game.execute(state, {.entry = Entry::Request, .code = claim_request, .values = blue}, {}, heard, emitted) ==
            Outcome::Refused);
    require(emitted.timeline_events.empty() && emitted.reads.empty());

    // A request type without a rule, or data out of its range, is refused.
    require(game.execute(state, {.entry = Entry::Request, .code = 2, .values = blue}, {}, heard, emitted) ==
            Outcome::Refused);
    const std::array<std::uint8_t, 1> third{2};
    auto open = game.initial({.mac = {9, 9, 9, 9, 9, 9}, .run_seed = 42});
    require(game.execute(open, {.entry = Entry::Request, .code = claim_request, .values = third}, {}, heard, emitted) ==
            Outcome::Refused);

    // The organizer's award (an ordinary root event) contributes to the root's own component and pushes a bonus
    // timeline event.
    const std::array<std::uint8_t, 1> red{0};
    emitted = {};
    require(game.execute(state, {.entry = Entry::Event, .code = award, .values = red}, {}, heard, emitted) ==
            Outcome::Applied);
    require(game.value(state, RefereeRed) == 5 && game.value(state, RefereeBlue) == 0);
    require(emitted.timeline_events == std::vector{Emitted::Message{bonus, {0}}});
}

/// A pausable partial-root package keeps its records free of a creation word; logic and package must agree on the ABI.
void package_bytes(bricks::tet::Library& library, std::vector<std::uint8_t> bytes) {
    constexpr std::size_t pause = 1 + 2 + 14 + 4; // 'G', str16 "partial-golden", revision.
    constexpr std::size_t abi = pause + 2;
    require(bytes[pause] == 0 && bytes[abi] == 2);

    auto pausable = bytes;
    pausable[pause] = 1;
    const auto paused = store(library, pausable);
    require(paused.index.allow_pause);
    const auto player = paused.load("player");
    require(!player->records_creation());

    auto bayou_abi = bytes;
    bayou_abi[abi] = 1;
    const auto mismatched = store(library, bayou_abi);
    require(mismatched.index.execution == PackageIndex::Execution::BayouJs);
    require(throws([&] { mismatched.load("player"); }));

    auto unknown = bytes;
    unknown[abi] = 3;
    require(throws([&] { bricks::tet::decode_package_index(unknown); }));
}

/**
 * Atomic events (tet/docs/neighborhood-interactions.md#atomic-events) in the partial-root runtime: the guard and every
 * operand read the state before the event; writes apply in order, so a field written twice composes.
 */
void atomic_events() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, 2);
            n.field([0, 0, 100, 0, 3, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 100, 0, 0, 0, 2, 0, 0, 1, 1, 1]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return n.read(0) >= 3;
                n.add(0, 5); n.add(1, n.read(0)); n.subtract(0, n.read(0));
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(logic, std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    require(game.execute(state, {.entry = Entry::Event, .code = 1}, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, 0) == 5 && game.value(state, 1) == 3);

    // The next event reads the 5 this one left.
    require(game.execute(state, {.entry = Entry::Event, .code = 1}, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, 0) == 5 && game.value(state, 1) == 8);
}

/**
 * Byte state (tet/docs/state-layout.md#packing): a u8, a u16, a u32 and a device id
 * field packed little endian at offsets 0, 1, 3 and 7. A write that does not fit its width fails the action, as one
 * outside its range does; the clamps stop at the u8 and u16 bounds; an id field takes the device's own id and its guard
 * compares it.
 */
void widths() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, 2);
            n.field([0, 0, 255, 0, 250, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 65535, 0, 65530, 0, 2, 0, 0, 1, 2, 1]);
            n.field([2, 0, 4294967295, 0, 7, 0, 3, 0, 0, 1, 4, 3]);
            n.field([3, 0, 4294967295, 0, 0, 0, 4, 0, 0, 1, 6, 7]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.event(2, false, 0, 255, 0, 255, 0);
            n.event(3, false, 0, 255, 0, 255, 0);
            n.event(4, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return event !== 4 || n.read(3) === n.self();
                if (event === 1) { n.add(0, 10); n.add(1, 10); }
                if (event === 2) { n.addClamped(0, 10); n.addClamped(1, 10); n.subtractClamped(2, 10); }
                if (event === 3) { n.set(3, n.self()); n.set(2, 4294967295); }
                if (event === 4) n.set(0, 256);
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(logic, std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    const bayou::ExecutionContext own{.owner_identity = 0x89ab'cdef};
    const auto run = [&](std::uint32_t code, const bayou::ExecutionContext& context = {}) {
        return game.execute(state, {.entry = Entry::Event, .code = code}, context, heard, emitted);
    };

    require(game.state_bytes() == 13 && game.placement(1).offset == 1 && game.placement(1).width == 2 &&
            game.placement(3).offset == 7 && game.placement(3).width == 6);
    require(state[0] == 250 && state[1] == 0xfa && state[2] == 0xff && state[3] == 7 &&
            std::all_of(state.begin() + 4, state.end(), [](std::uint8_t byte) { return byte == 0; }));

    // 260 and 65,540 fit no u8 and no u16: the action fails whole.
    const auto before = state;
    require(run(1) == Outcome::Failed && state == before);

    // The clamps stop at the bounds, which are the widths' here.
    require(run(2) == Outcome::Applied && game.value(state, 0) == 255 && game.value(state, 1) == 65'535 &&
            game.value(state, 2) == 0 && state[0] == 0xff && state[1] == 0xff && state[2] == 0xff);
    require(run(1) == Outcome::Failed && run(2) == Outcome::Applied && game.value(state, 0) == 255);

    // The device's own id in six bytes, little endian; a u32 at its maximum beside it.
    require(run(3, own) == Outcome::Applied && game.value(state, 3) == 0x89ab'cdef &&
            game.value(state, 2) == 0xffff'ffff);
    require(state[7] == 0xef && state[8] == 0xcd && state[9] == 0xab && state[10] == 0x89 && state[11] == 0 &&
            state[12] == 0 && state[13] == 0);

    // The id guard compares; 256 in the u8 field fails as the clamps never would.
    require(run(4) == Outcome::Refused && run(4, own) == Outcome::Failed && game.value(state, 0) == 255);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    const auto bytes = read_hex(argv[1]);
    require(bytes.size() > 100);

    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    bricks::tet::Library library(&cache_a, &cache_b);
    const auto golden = store(library, bytes);
    layout(golden);
    player_events(golden);
    reactions_and_schedules(golden);
    referee_rules(golden);
    package_bytes(library, bytes);
    atomic_events();
    widths();
    std::cout << "partial-root runtime JsGame on the golden package passed\n";
}
