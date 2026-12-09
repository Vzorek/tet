// JsGame in the partial-root runtime (package ABI 2), run on the golden package the TypeScript build pins
// (tet/ts/test/partial-package.test.ts). See tet/docs/partial-root-games.md, step 4.

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/game/random.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "support/payloads.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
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

/// A pausable package's partial-root class records its events' creation times; logic and package must agree on the ABI.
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
    require(throws([&] { bricks::tet::decode_package_index(bayou_abi); })); // Bayou reconciles "always".
    bayou_abi[pause] = 4;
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
 * field packed little endian at offsets 0, 1, 3 and 7. A write past a number's range clamps to it,
 * as the clamped operations do; an id field takes the device's own id
 * whole, and its guard compares it.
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

    // 260 and 65,540 fit no u8 and no u16: the writes clamp to the bounds, which are the widths' here.
    require(run(1) == Outcome::Applied && game.value(state, 0) == 255 && game.value(state, 1) == 65'535);

    // So do the clamped operations.
    require(run(2) == Outcome::Applied && game.value(state, 0) == 255 && game.value(state, 1) == 65'535 &&
            game.value(state, 2) == 0 && state[0] == 0xff && state[1] == 0xff && state[2] == 0xff);

    // The device's own id in six bytes, little endian; a u32 at its maximum beside it.
    require(run(3, own) == Outcome::Applied && game.value(state, 3) == 0x89ab'cdef &&
            game.value(state, 2) == 0xffff'ffff);
    require(state[7] == 0xef && state[8] == 0xcd && state[9] == 0xab && state[10] == 0x89 && state[11] == 0 &&
            state[12] == 0 && state[13] == 0);

    // The id guard compares; 256 in the u8 field clamps to 255.
    require(run(4) == Outcome::Refused && run(4, own) == Outcome::Applied && game.value(state, 0) == 255);
}

/**
 * A request rule whose action branches (tet/docs/game-build.md): after its own guard, the first of its arms whose
 * guard holds runs, and none refuses it; the guard phase alone answers the rule's own guard. A branched reaction's
 * arms are its own.
 */
void branched_rules() {
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, 2);
            n.field([0, 0, 100, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
            n.event(1, true, 0, 255, 0, 255, 0);
            n.rule(2, 1);
            n.on(3, 1);
            n.arm(2, 4, 2);
            n.arm(3, 6, 1);
            n.install(function(entry, phase) {
                switch (entry) {
                    case 1: if (phase === 0) return true; n.set(0, 1); return true;
                    case 2: return phase !== 0 || n.read(0) < 10;
                    case 3: return true;
                    case 4: if (phase === 0) return n.read(0) === 1; n.add(0, 1); return true;
                    case 5: if (phase === 0) return n.read(0) === 2; n.add(0, 5); return true;
                    case 6: if (phase === 0) return n.read(0) === 7; n.set(0, 20); return true;
                }
                return false;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(logic, std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    const auto run = [&](Entry entry, Game::Phases phases = Game::Phases::Both) {
        return game.execute(state, {.entry = entry, .code = 1}, {}, heard, emitted, phases);
    };

    // At 0 no arm holds; the rule's own guard does.
    require(run(Entry::Request) == Outcome::Refused && run(Entry::Request, Game::Phases::Guard) == Outcome::Applied);
    require(run(Entry::Reaction) == Outcome::Refused && run(Entry::Event) == Outcome::Applied);

    // At 1 the first arm, at 2 the second; at 7 neither, and the reaction's only arm holds.
    require(run(Entry::Request) == Outcome::Applied && game.value(state, 0) == 2);
    require(run(Entry::Request) == Outcome::Applied && game.value(state, 0) == 7);
    require(run(Entry::Request) == Outcome::Refused && run(Entry::Reaction) == Outcome::Applied &&
            game.value(state, 0) == 20);

    // Past its own guard, no arm is asked.
    require(run(Entry::Request) == Outcome::Refused && game.value(state, 0) == 20);

    auto broken = logic;
    broken.replace(broken.find("n.arm(2, 4, 2)"), 14, "n.arm(1, 4, 2)"); // An event's arms are events.
    require(throws([&] { Game(broken, std::nullopt); }));
}

/**
 * Every write to a number clamps to its field's bounds, local and global alike, to a nonzero minimum too:
 * a local u8 of 10 to 200
 * and a global u16 of 5 to 1,000, by `add`, `subtract` and `set` past either bound. The root class's own events run
 * the same `JsGame::set`.
 */
void clamps() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, 2);
            n.field([0, 10, 200, 0, 50, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 5, 1000, 0, 500, 0, 2, 0, 0, 3, 2, 1]);
            for (var e = 1; e <= 4; ++e) n.event(e, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return true;
                if (event === 1) { n.add(0, 300); n.add(1, 2000); }
                if (event === 2) { n.subtract(0, 255); n.subtract(1, 5000); }
                if (event === 3) { n.set(0, 5); n.set(1, 2000); }
                if (event === 4) { n.set(0, 250); n.set(1, 0); }
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(logic, std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    const auto run = [&](std::uint32_t code) {
        return game.execute(state, {.entry = Entry::Event, .code = code}, {}, heard, emitted);
    };

    require(run(1) == Outcome::Applied && game.value(state, 0) == 200 && game.value(state, 1) == 1000);
    require(run(2) == Outcome::Applied && game.value(state, 0) == 10 && game.value(state, 1) == 5);
    require(run(3) == Outcome::Applied && game.value(state, 0) == 10 && game.value(state, 1) == 1000);
    require(run(4) == Outcome::Applied && game.value(state, 0) == 200 && game.value(state, 1) == 5);
}

/**
 * Containers (tet/docs/state-layout.md#containers): a ring of 3 four-bit numbers at byte 1, a stack of 2 device ids at
 * byte 3 and an array of 3 six-bit numbers, all 7 at first, at byte 15, packed from bit 0, the all-ones pattern an
 * empty slot. A full ring drops its oldest element, a full stack or empty one fails the action, a read past the size
 * refuses the guard, and a device adapter reads past it as undefined.
 */
void containers() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, 2);
            n.field([0, 0, 100, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
            n.field([3, 4, 0, 14, 0, 1], 0);
            n.field([2, 48, 0, 281474976710654, 0, 3], 1);
            n.field([3, 6, 0, 60, 7, 15], 2);
            for (var i = 1; i <= 8; ++i) n.event(i, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return event === 2 ? n.read(0, 2, 0) >= 6 : event === 8 ? n.read(0, 1, 2) >= 0 : true;
                if (event === 1) n.set(0, 5 + n.read(0, 0, 0), 0);
                if (event === 2) n.set(0, n.read(0, 1, 0));
                if (event === 3) n.set(1, n.self(), 0);
                if (event === 4) n.set(1, 0, 1);
                if (event === 5) { n.set(2, 60, 3, 1); n.set(2, n.read(2, 1, 0), 3, 2); }
                if (event === 6) n.set(2, 63, 3, 0);
                if (event === 7) n.set(0, 0, 2);
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.renderer(function() { return n.read(0, 0, 0) + " " + n.read(0, 1, 2) + " " + n.read(1, 2, 0) + " " + n.read(2, 3, 60); });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(logic, adapter);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    const bayou::ExecutionContext own{.owner_identity = 0x89ab'cdef'0123};
    const auto run = [&](std::uint32_t code) {
        return game.execute(state, {.entry = Entry::Event, .code = code}, own, heard, emitted);
    };

    // Empty slots and padding are ones; the array holds its fill, 7, three times in 18 bits.
    require(game.state_bytes() == 18 && state[1] == 0xff && state[2] == 0xff &&
            std::all_of(state.begin() + 3, state.begin() + 15, [](std::uint8_t byte) { return byte == 0xff; }));
    require(state[15] == 0xc7 && state[16] == 0x71 && state[17] == 0xfc);

    // Element 2 is past the size: the guard is refused, whatever it compares.
    require(run(1) == Outcome::Applied && run(8) == Outcome::Refused);
    require(run(1) == Outcome::Applied && run(1) == Outcome::Applied && run(8) == Outcome::Applied);

    // The full ring drops 5 for 8: 6, 7, 8 in twelve bits.
    require(run(1) == Outcome::Applied && state[1] == 0x76 && state[2] == 0xf8);
    require(run(2) == Outcome::Applied && game.value(state, 0) == 6);
    require(game.render(state, false, {}) == "3 8 undefined false");

    // A full stack refuses the push; popping an empty one fails.
    require(run(3) == Outcome::Applied && run(3) == Outcome::Applied && run(3) == Outcome::Failed);
    require(state[3] == 0x23 && state[8] == 0x89 && state[9] == 0x23);
    require(run(4) == Outcome::Applied && run(4) == Outcome::Applied && run(4) == Outcome::Failed);

    // The array's writes compose; 63 is its empty pattern, outside 0..60.
    require(run(5) == Outcome::Applied && run(6) == Outcome::Failed);
    require(game.render(state, false, {}) == "3 8 undefined true");

    // A cleared ring has no last element.
    require(run(7) == Outcome::Applied && state[1] == 0xff && state[2] == 0xff && run(2) == Outcome::Refused);
}

/// Committed global values as the root published them, by field code.
struct Published final : bricks::tet::partial::Replay::Recorded {
    std::map<std::uint32_t, std::uint64_t> values;

    std::optional<std::uint64_t> global(std::uint32_t code) const override {
        const auto found = values.find(code);
        return found == values.end() ? std::nullopt : std::optional(found->second);
    }
};

/// Nobody else plays.
struct Alone final : bricks::tet::partial::StateCarrier::Directory {
    bool has(std::uint64_t) const override {
        return false;
    }

    std::optional<std::size_t> class_of(bricks::tet::DeviceId) const override {
        return std::nullopt;
    }
};

/**
 * A device of a game with a full root in the default mode on `LocalPlay` (tet/docs/commitment-engine.md#on-the-device):
 * local `ecto`, global `score` (at most 3) and `late`. `bust` adds to ecto and score; `copy`, guarded on score, sets
 * late to score, adds to score and to ecto. The device is the only writer of its global fields: a global write that
 * breaks a bound clamps to it and the event applies, and a restart shows the same.
 */
void global_device() {
    namespace partial = bricks::tet::partial;
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, 2);
            n.field([0, 0, 100, 0, 0, 0, 65537, 0, 0, 1, 1, 0]);
            n.field([1, 0, 3, 0, 0, 0, 65538, 0, 0, 3, 1, 1]);
            n.field([2, 0, 255, 0, 0, 0, 65539, 0, 0, 3, 1, 2]);
            n.event(1, true, 0, 255, 0, 255, 0);
            n.event(2, true, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return event === 1 || n.read(1) >= 1;
                if (event === 1) { n.add(0, 1); n.add(1, 1); }
                if (event === 2) { n.set(2, n.read(1)); n.add(1, 1); n.add(0, 1); }
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.adapter(function(event) { return event === "bust" ? [1] : event === "copy" ? [2] : []; });
        })(__mjaculusModules["tet-bayou"]);
    )";
    enum Word : std::size_t { Ecto, Score, Late };

    Game game(logic, adapter);
    esp_partition_t flash(16 * 4096);
    bricks::tet::DeviceJournal journal(&flash);
    require(journal.start_run(Bytes{1}));
    const Alone alone;
    partial::StateCarrier carrier([] { return std::uint64_t{3}; }, alone, {}, {});
    partial::Outbox outbox;
    partial::LocalPlay play(game, journal, carrier, outbox);
    play.open(5, 2);
    const auto at = [&](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };
    using Result = partial::LocalPlay::Result;

    // Bust raises ecto and score; copy's guard holds on score 1 and sets late to it.
    require(play.input("bust", at(1)) == Result::Applied && play.input("copy", at(2)) == Result::Applied);
    require(play.value(Ecto) == 2 && play.value(Score) == 2 && play.value(Late) == 1);

    // The second bust raises score to 3; the third would raise it to 4, which clamps to 3, and its ecto applies.
    require(play.input("bust", at(3)) == Result::Applied && play.input("bust", at(4)) == Result::Applied);
    require(play.value(Ecto) == 4 && play.value(Score) == 3);

    // So does copy: late takes score, score stays at its bound.
    require(play.input("copy", at(5)) == Result::Applied && play.value(Ecto) == 5 && play.value(Late) == 3);

    play.open(5, 2);
    require(play.value(Ecto) == 5 && play.value(Score) == 3 && play.value(Late) == 3 && play.sequence() == 6);
}

/**
 * Random captures on `LocalPlay` (tet/docs/game-build.md): `hit` draws a damage of 5 to 20 and a list of three loot
 * values of 1 to 10, and stores the damage and the list's first and last elements. Each draw is `capture_word` keyed by
 * the run, the device, the event's sequence, the capture and the element, so a restart replays the same values.
 */
void random_draws() {
    namespace partial = bricks::tet::partial;
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, 2);
            n.field([0, 0, 255, 0, 0, 0, 65537, 0, 0, 1, 1, 0]);
            n.field([1, 0, 255, 0, 0, 0, 65538, 0, 0, 1, 1, 1]);
            n.field([2, 0, 255, 0, 0, 0, 65539, 0, 0, 1, 1, 2]);
            n.event(1, true, 0, 255, 0, 255, 0);
            n.captureDefinition(1, 1, 5, 20, 1, 0);
            n.captureDefinition(1, 2, 1, 10, 3, 0);
            n.install(function(event, phase) {
                if (phase === 0) return true;
                n.set(0, n.capture(1, 0)); n.set(1, n.capture(2, 0)); n.set(2, n.capture(2, 2));
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.adapter(function(event) { return event === "hit" ? [1] : []; });
        })(__mjaculusModules["tet-bayou"]);
    )";
    enum Word : std::size_t { Damage, FirstLoot, LastLoot };
    constexpr std::uint32_t run = 5;
    constexpr bricks::tet::DeviceId owner = 0x02'00'00'00'12'34;
    // The draw of `element` of capture `code` in the event with `sequence`, as LocalPlay keys it.
    const auto drawn = [](std::uint32_t sequence, std::uint32_t code, std::uint32_t element, std::uint32_t min,
                          std::uint32_t max) {
        const bayou::ExecutionContext context{.id = {.origin = static_cast<bayou::Origin>(owner), .sequence = sequence},
                                              .epoch = run,
                                              .origin_identity = owner,
                                              .owner_identity = owner};
        return bayou::detail::bounded_capture(bayou::detail::capture_word(context, 1, code, element), min, max);
    };

    Game game(logic, adapter);
    esp_partition_t flash(16 * 4096);
    bricks::tet::DeviceJournal journal(&flash);
    require(journal.start_run(Bytes{1}));
    const Alone alone;
    partial::StateCarrier carrier([] { return std::uint64_t{3}; }, alone, {}, {});
    partial::Outbox outbox;
    partial::LocalPlay play(game, journal, carrier, outbox);
    play.open(run, owner);
    const auto at = [](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };
    const auto holds = [&](std::uint32_t sequence) {
        return play.value(Damage) == drawn(sequence, 1, 0, 5, 20) &&
               play.value(FirstLoot) == drawn(sequence, 2, 0, 1, 10) &&
               play.value(LastLoot) == drawn(sequence, 2, 2, 1, 10);
    };

    require(play.input("hit", at(1)) == partial::LocalPlay::Result::Applied && holds(1));
    require(play.value(Damage) >= 5 && play.value(Damage) <= 20 && play.value(LastLoot) >= 1 &&
            play.value(LastLoot) <= 10);
    require(play.input("hit", at(2)) == partial::LocalPlay::Result::Applied && holds(2));

    // The next event draws anew; a restart replays both events' draws.
    require(drawn(1, 1, 0, 5, 20) != drawn(2, 1, 0, 5, 20) || drawn(1, 2, 2, 1, 10) != drawn(2, 2, 2, 1, 10));
    play.open(run, owner);
    require(play.sequence() == 3 && holds(2));
}

/**
 * The full-root class of `views`: local `ecto` (a u16), global `score` (at most 3) and `late`. `bust` reads the
 * singleton's `lights` with `observe.global`, guarded on it, and adds to ecto and score; `copy`, guarded on score, sets
 * late to score and adds to score and ecto; the `drain` tick adds to ecto and late every second. Its reaction to
 * timeline event 1 branches: on a score it adds to ecto, else to score; its rule as the responder of transaction 1, whose leg brings it one ecto, adds
 * 30,000 ecto for each point of score.
 */
const std::string views_logic = R"(
    (function(n) {
        n.configure(true, 1, 2);
        n.field([0, 0, 65535, 0, 0, 0, 65537, 0, 0, 1, 2, 0]);
        n.field([1, 0, 3, 0, 0, 0, 65538, 0, 0, 3, 1, 2]);
        n.field([2, 0, 255, 0, 0, 0, 65539, 0, 0, 3, 1, 3]);
        n.transaction(1, 2, 0, 5000, 0);
        n.leg(1, 2, 0, 1, 0, 0, 0);
        n.event(1, true, 0, 255, 0, 255, 0);
        n.observe(1, 1, 0, 1, 8, 131073, 0, 0);
        n.event(2, true, 0, 255, 0, 255, 0);
        n.event(3, true, 0, 255, 0, 255, 0);
        n.tick(3, 1000, 10000);
        n.on(4, 1);
        n.respond(5, 1);
        n.arm(4, 6, 2);
        n.arm(5, 8, 1);
        n.message(1, 1, 0, 0, 0);
        n.install(function(event, phase) {
            if (phase === 0) return event === 1 ? n.capture(1, 0) === 1 : (event !== 2 && event !== 6) || n.read(1) >= 1;
            if (event === 1) { n.add(0, 1); n.add(1, 1); }
            if (event === 2) { n.set(2, n.read(1)); n.add(1, 1); n.add(0, 1); }
            if (event === 3) { n.add(0, 1); n.add(2, 1); }
            if (event === 6) n.add(0, 1);
            if (event === 7) n.add(1, 1);
            if (event === 8) n.add(0, n.read(1) * 30000);
            return true;
        });
    })(__mjaculusModules["tet-bayou"]);
)";
const std::string views_adapter = R"(
    (function(n) {
        n.adapter(function(event) { return event === "bust" ? [1] : event === "copy" ? [2] : []; });
    })(__mjaculusModules["tet-bayou"]);
)";

/// A device of `views_logic` on its own journal.
struct Viewed {
    esp_partition_t flash{64 * 4096};
    bricks::tet::DeviceJournal journal{&flash};
    bricks::tet::partial::StateCarrier carrier;
    bricks::tet::partial::Outbox outbox;
    bricks::tet::partial::LocalPlay play;

    Viewed(Game& game, const bricks::tet::partial::StateCarrier::Directory& directory)
        : carrier([] { return std::uint64_t{3}; }, directory, {}, {}), play(game, journal, carrier, outbox) {
        require(journal.start_run(Bytes{1}));
        play.open(5, 2);
    }

    /// The device's records in its order into `view`.
    void admit(bricks::tet::partial::DeviceView& view) {
        journal.records(
            [&](const bricks::tet::DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                view.admit(bytes);
                return true;
            });
    }
};

/**
 * A full root's view of a device of `views_logic` (tet/docs/commitment-engine.md#the-engine-on-the-root). Random play
 * (busts and copies while the lights go on and off, merged drain runs, timeline events, restarts) replays into a view
 * equal to the device's state. A responder's rule replays as
 * the device ran it, whatever the root heard published since.
 */
void views() {
    namespace partial = bricks::tet::partial;
    using Result = partial::LocalPlay::Result;
    enum Word : std::size_t { Ecto, Score };
    constexpr std::uint32_t lights = 131073;

    Game game(views_logic, views_adapter);
    const Alone alone;
    const partial::Replay::Committed none{};
    const auto at = [](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };

    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        Viewed device(game, alone);
        auto& play = device.play;
        Published heard;
        play.interactions().published = &heard;
        play.snapshot_every = 7;
        play.open(5, 2);
        std::mt19937 random(seed);
        std::uint64_t now = 0;

        for (int step = 0; step < 300; ++step) {
            now += 200 + random() % 1300;
            play.tick(at(now));
            const auto action = random() % 10;

            if (action <= 1) {
                heard.values[lights] = random() % 2;
            } else if (action <= 4) {
                play.input("bust", at(now));
            } else if (action == 5) {
                play.input("copy", at(now));
            } else if (action == 6) {
                play.control();
            } else if (action == 7 && random() % 4 == 0) {
                play.open(5, 2); // A restart: the open run is lost with the RAM.
            } else if (action == 8) {
                require(play.timeline_event(play.timeline_events() + 1, 1, {}, at(now)) == Result::Applied);
            }
        }

        play.control();
        const auto live = play.state();
        const auto sequence = play.sequence();
        partial::DeviceView view(game, 5, 2, none);
        device.admit(view);
        play.open(5, 2);
        require(view.actual() == live && play.state() == live && view.sequence() == sequence);
        require(view.should() == live); // With no committed values to read, it judges as the device did.
    }

    // A responder's rule, applied twice: once on score 0 and once on score 3, which makes its 90,000 ecto break the
    // bound on the device, so it never acted there; the view replays both as the device ran them.
    partial::DeviceView answers(game, 5, 2, none);
    partial::LocalRecords::Bytes bytes;
    const auto ending = [&](bool acted) {
        const auto encoded = partial::Report{.transaction = 1,
                                             .role = bayou::TransactionRole::Responder,
                                             .acted = acted,
                                             .sequence = 1,
                                             .counterpart = 7}
                                 .encode();
        const partial::Outbox::Request request{.type = partial::Report::type, .data = {encoded.begin(), encoded.end()}};
        return copy(partial::LocalRecords::encode(request, bytes));
    };
    const Bytes bust =
        copy(partial::LocalRecords::encode(partial::LocalRecords::Event{.code = 1, .values = Bytes{1}}, bytes));

    for (const auto& record : {ending(true), bust, bust, bust, ending(false)})
        answers.admit(record);

    require(game.value(answers.actual(), Score) == 3 && game.value(answers.actual(), Ecto) == 5 &&
            answers.sequence() == 6 && answers.covered() == 4);
}

/**
 * The should view judges again (tet/docs/commitment-engine.md#the-two-views): a bust read the lights on, but the
 * committed lights are off, and one made while the run was paused by the session clock its record holds, are both left
 * out of the should view and kept in the actual view.
 */
void judged() {
    namespace partial = bricks::tet::partial;
    enum Word : std::size_t { Ecto, Score };

    struct Judge final : partial::Replay::Committed {
        std::uint64_t lights = 1;

        std::optional<std::uint64_t> global(std::uint32_t) const override {
            return lights;
        }

        bool running(std::uint32_t session) const override {
            return session < 5000;
        }
    } judge;

    Game game(views_logic, views_adapter);
    partial::DeviceView view(game, 5, 2, judge);
    partial::LocalRecords::Bytes bytes;
    const auto bust = [&](std::uint32_t made) {
        return copy(partial::LocalRecords::encode(
            partial::LocalRecords::Event{.code = 1, .values = Bytes{1}, .made = made}, bytes));
    };

    view.admit(bust(1000));
    judge.lights = 0;
    view.admit(bust(2000));
    judge.lights = 1;
    view.admit(bust(6000));
    require(game.value(view.actual(), Score) == 3 && game.value(view.actual(), Ecto) == 3);
    // The should view leaves out the bust on lights off and the one made in a pause.
    require(game.value(view.should(), Score) == 1 && game.value(view.should(), Ecto) == 1 && view.sequence() == 4);
}

/**
 * A full root's `RootViews`. A record is archived as sent, so a restart replays the same views. A record that no longer
 * applies, or a malformed `V`, marks its device broken and changes nothing; the device's later records are admitted
 * and not applied. A device not yet listed is retried.
 */
void root_views() {
    namespace partial = bricks::tet::partial;
    using Result = partial::RootViews::Result;
    constexpr std::uint32_t lights = 131073;

    const Alone alone;
    const auto load = [](std::size_t) { return std::make_unique<Game>(views_logic, views_adapter); };
    const auto at = [](std::uint64_t second) {
        const auto ms = static_cast<std::uint32_t>(second * 1000);
        return bayou::DeviceTime{.now = ms, .game = ms};
    };

    // Three busts, each heard the lights on.
    auto game = load(0);
    Viewed device(*game, alone);
    Published heard;
    heard.values[lights] = 1;
    device.play.interactions().published = &heard;

    for (const std::uint64_t second : {1, 5, 7})
        require(device.play.input("bust", at(second)) == partial::LocalPlay::Result::Applied);

    std::vector<Bytes> records;
    device.journal.records(
        [&](const bricks::tet::DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            records.push_back(copy(bytes));
            return true;
        });
    require(records.size() == 3);

    const partial::Replay::Committed none{};
    partial::RootViews live(5, load, {}, {});
    require(live.check(2, 1) == Result::Unlisted);
    live.add(2, 2, 0, {});
    std::vector<Bytes> archive;
    std::array<std::uint8_t, 2048> buffer{};

    const auto admit = [&](bricks::tet::DeviceId id, std::span<const std::uint8_t> record) {
        const partial::DeviceRecord archived{.device = id, .record = record};
        archive.push_back(copy(*archived.encode(buffer)));
        live.admit(partial::DeviceRecord::decode(archive.back()));
    };

    require(live.check(2, 1) == Result::Next && live.check(2, 2) == Result::Gap);
    admit(2, records[0]);
    admit(2, records[1]);
    require(live.check(2, 1) == Result::Duplicate);

    const auto& viewed = *live.device(2);
    require(viewed.broken.empty() && viewed.admitted == 2 && game->value(viewed.view->actual(), 1) == 2);

    // A record that no longer applies marks the device broken and changes its view not; its next is not applied.
    const auto actual = viewed.view->actual();
    admit(2, Bytes{'Z'});
    admit(2, records[2]);
    require(!viewed.broken.empty() && viewed.admitted == 4 && viewed.view->actual() == actual);

    // So does a malformed `V` of a host.
    live.add(4, 4, 0, {});
    admit(4, Bytes{'V', 1});
    require(live.device(4)->broken == "malformed visit record");

    // A restart replays the archive into the same views.
    partial::RootViews replayed(5, load, {}, {});
    replayed.add(2, 2, 0, {});
    replayed.add(4, 4, 0, {});

    for (const auto& bytes : archive)
        replayed.admit(partial::DeviceRecord::decode(bytes));

    const auto& again = *replayed.device(2);
    require(again.broken == viewed.broken && again.admitted == 4 && again.view->actual() == actual);
    require(replayed.device(4)->broken == live.device(4)->broken);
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
    clamps();
    branched_rules();
    containers();
    global_device();
    random_draws();
    views();
    judged();
    root_views();
    std::cout << "partial-root runtime JsGame on the golden package passed\n";
}
