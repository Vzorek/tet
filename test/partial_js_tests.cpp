// JsGame in the partial-root runtime (package ABI 2), run on the golden package the TypeScript build pins
// (tet/ts/test/partial-package.test.ts). See tet/docs/partial-root-games.md, step 4.

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_views.hpp"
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
    require(player->records_creation());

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
 * A device of a game with a full root in the default mode on `LocalPlay`
 * (tet/docs/neighborhood-interactions.md#global-state-on-the-device): local `ecto`, global `score` (at most 3) and
 * `late`. `bust` adds to ecto and score; `copy`, guarded on score, sets late to score, adds to score and to ecto. A
 * global write that breaks a bound drops the event's global writes whole and keeps its local part; the device adopts
 * newer published values that cover its own global writes, journaled as `G`, so a restart shows what it showed.
 */
void split_device() {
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
    constexpr std::uint32_t score = 65538, late = 65539;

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
    Published published;

    play.snapshot_every = 5;

    // Bust raises ecto and score; copy's guard holds on score 1 and sets late to it.
    require(play.input("bust", at(1)) == Result::Applied && play.input("copy", at(2)) == Result::Applied);
    require(play.value(Ecto) == 2 && play.value(Score) == 2 && play.value(Late) == 1);

    // The second bust would raise score to 4: its global write is dropped, its ecto kept.
    require(play.input("bust", at(3)) == Result::Applied && play.input("bust", at(4)) == Result::Applied);
    require(play.value(Ecto) == 4 && play.value(Score) == 3);

    // Copy's late would fit, its score not: the global writes go whole, late included. Its record is the fifth: a `P`
    // follows it.
    require(play.input("copy", at(5)) == Result::Applied && play.value(Ecto) == 5 && play.value(Score) == 3 &&
            play.value(Late) == 1);

    // Record 3 was the last to change a global field: a publication of revision 2 lags it and is not adopted.
    published.values = {{score, 0}, {late, 9}};
    require(play.covered() == 3 && !play.adopt(2, published, 6) && play.value(Score) == 3 && play.adopted() == 0);

    // Revision 3 covers it; only a newer revision after it, and only the fields it answers in range.
    require(play.adopt(3, published, 6) && play.value(Score) == 0 && play.value(Late) == 9 && play.value(Ecto) == 5);
    require(!play.adopt(3, published, 6));
    published.values = {{score, 4}};
    require(play.adopt(4, published, 6) && play.value(Score) == 0 && play.adopted() == 4);

    // A restart shows what the device showed: the `P`, then the `G` of revision 3; revision 4 changed nothing and
    // journaled nothing.
    play.open(5, 2);
    require(play.replayed() == 0 && play.value(Ecto) == 5 && play.value(Score) == 0 && play.value(Late) == 9 &&
            play.adopted() == 3 && play.covered() == 3);

    // Copy's guard holds on an adopted score, live and again in replay, which applies the `G` before it.
    published.values = {{score, 1}};
    require(play.adopt(5, published, 7) && play.input("copy", at(8)) == Result::Applied);
    require(play.value(Late) == 1 && play.value(Score) == 2 && play.value(Ecto) == 6 && play.covered() == 6);
    play.open(5, 2);
    require(play.replayed() == 1 && play.value(Ecto) == 6 && play.value(Score) == 2 && play.value(Late) == 1 &&
            play.adopted() == 5 && play.covered() == 6);

    // A full journal refuses an adoption, and the device takes nothing more.
    for (const std::size_t size : {200, 1}) {
        while (journal.append(Bytes(size, 'Z')))
            ;
    }

    published.values = {{score, 0}};
    require(!play.adopt(6, published, 9) && play.full() && play.value(Score) == 2 && play.adopted() == 5);
    require(!play.adopt(7, published, 9));
}


/**
 * The full-root class of `views`: local `ecto` (a u16), global `score` (at most 3) and `late`. `bust` reads the
 * singleton's `lights` with `observe.global`, guarded on it, and adds to ecto and score, its merge action to late;
 * `copy`, guarded on score, sets late to score and adds to score and ecto; the `drain` tick adds to ecto and late every
 * second. Its reaction to timeline event 1 adds to score; its rule as the responder of transaction 1, whose leg brings
 * it one ecto, adds 30,000 ecto for each point of score.
 */
const std::string views_logic = R"(
    (function(n) {
        n.configure(true, 1, 2);
        n.field([0, 0, 65535, 0, 0, 0, 65537, 0, 0, 1, 2, 0]);
        n.field([1, 0, 3, 0, 0, 0, 65538, 0, 0, 3, 1, 2]);
        n.field([2, 0, 255, 0, 0, 0, 65539, 0, 0, 3, 1, 3]);
        n.transaction(1, 2, 0, 5000, 0);
        n.leg(1, 2, 0, 1, 0);
        n.event(1, true, 0, 255, 0, 255, 0);
        n.observe(1, 1, 0, 1, 8, 131073, 0, 0);
        n.event(2, true, 0, 255, 0, 255, 0);
        n.event(3, true, 0, 255, 0, 255, 0);
        n.tick(3, 1000, 10000);
        n.on(4, 1);
        n.respond(5, 1);
        n.message(1, 1, 0, 0, 0);
        n.install(function(event, phase) {
            if (phase === 0) return event === 1 ? n.capture(1, 0) === 1 : event !== 2 || n.read(1) >= 1;
            if (phase === 2) { if (event === 1) n.add(2, 1); return true; }
            if (event === 1) { n.add(0, 1); n.add(1, 1); }
            if (event === 2) { n.set(2, n.read(1)); n.add(1, 1); n.add(0, 1); }
            if (event === 3) { n.add(0, 1); n.add(2, 1); }
            if (event === 4) n.add(1, 1);
            if (event === 5) n.add(0, n.read(1) * 30000);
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

    /// The device's records in its order into `views`, `each` told every record's index first; the verdicts.
    std::vector<bricks::tet::partial::DeviceViews::Judged>
    admit(bricks::tet::partial::DeviceViews& views, const bayou::Reads& committed,
          std::span<const bricks::tet::partial::DeviceViews::Pause> unheard = {},
          const std::function<void(std::size_t)>& each = {}) {
        std::vector<bricks::tet::partial::DeviceViews::Judged> out;
        std::size_t index = 0;

        journal.records(
            [&](const bricks::tet::DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                if (each)
                    each(index++);

                const auto judged = views.admit(bytes, committed, unheard);
                out.insert(out.end(), judged.begin(), judged.end());
                return true;
            });

        return out;
    }
};

/**
 * The root's views of a device of `views_logic` (tet/docs/neighborhood-interactions.md#the-root-ordering-commit-and-
 * the-two-views). Random play (busts and copies while the lights go on and off, merged drain runs, timeline events,
 * adoptions of random committed values, restarts) replays into an actual view equal to the device's state. An
 * adoption while a merged run is open journals the run first. A device that only reacts adopts once its `L` is
 * covered. Then verdicts, in a pausable game: a bust applied; one dropped as the committed lights are off, whose merge
 * action runs; one skipped, made during a pause the device did not hear, by the session clock; one the device split on
 * score's bound applied in the should view, which has room; a merged run across an unheard pause, judged firing by
 * firing; and a responder's rule judged, dropped where the committed score makes its local write break a bound.
 */
void views() {
    namespace partial = bricks::tet::partial;
    using Verdict = partial::DeviceViews::Verdict;
    using Judged = partial::DeviceViews::Judged;
    using Result = partial::LocalPlay::Result;
    enum Word : std::size_t { Ecto, Score, Late };
    constexpr std::uint32_t score = 65538, late = 65539, lights = 131073;

    Game game(views_logic, views_adapter);
    const Alone alone;
    const auto at = [](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };

    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        Viewed device(game, alone);
        auto& play = device.play;
        Published heard, published;
        play.interactions().published = &heard;
        play.snapshot_every = 7;
        play.open(5, 2);
        std::mt19937 random(seed);
        std::uint64_t now = 0;

        for (int step = 0; step < 300; ++step) {
            now += 200 + random() % 1300;
            play.tick(at(now));
            const auto action = random() % 10;

            if (action == 0) {
                heard.values[lights] = random() % 2;
            } else if (action <= 3) {
                play.input("bust", at(now));
            } else if (action == 4) {
                play.input("copy", at(now));
            } else if (action == 5) {
                published.values = {{score, random() % 5}, {late, random() % 300}};
                const auto revision = std::max(play.adopted() + 1, play.covered()) + random() % 2;
                require(play.adopt(revision, published, now));
            } else if (action == 6) {
                play.control(now);
            } else if (action == 7 && random() % 4 == 0) {
                play.open(5, 2); // A restart: the open run is lost with the RAM.
            } else if (action == 8) {
                require(play.timeline_event(play.timeline_events() + 1, 1, {}, at(now)) == Result::Applied);
            }
        }

        play.control(now);
        const auto live = play.state();
        const auto sequence = play.sequence();
        partial::DeviceViews views(game, 5, 2);
        device.admit(views, published);

        // An adoption that changed nothing journaled nothing: the device's restart and the view agree on the revision.
        play.open(5, 2);
        require(views.actual() == live && play.state() == live && views.sequence() == sequence &&
                views.adopted() == play.adopted());
    }

    // Drain at 1 to 3 s, one open run; an adoption of a new late journals the run first, then its `G`, and the run
    // goes on in a new one.
    {
        Viewed device(game, alone);
        auto& play = device.play;
        Published published;
        published.values = {{late, 200}};
        require(play.tick(at(500)) == 0);

        for (std::uint64_t second = 1; second <= 3; ++second)
            require(play.tick(at(second * 1000)) == 1);

        require(play.merged() == 3 && play.covered() == 3 && play.adopt(3, published, 3'500) && play.merged() == 0);
        require(play.tick(at(4'000)) == 1 && play.tick(at(5'000)) == 1);
        play.control(5'500);
        require(play.value(Late) == 202 && play.value(Ecto) == 5);

        const auto live = play.state();
        partial::DeviceViews views(game, 5, 2);
        device.admit(views, published);
        play.open(5, 2);
        require(play.state() == live && views.actual() == live && views.sequence() == 6);
    }

    // A device that only reacts: each `L` takes its number, so a publication of the second covers it.
    {
        Viewed device(game, alone);
        auto& play = device.play;
        Published published;
        published.values = {{score, 1}};
        require(play.timeline_event(1, 1, {}, at(1'000)) == Result::Applied &&
                play.timeline_event(2, 1, {}, at(2'000)) == Result::Applied);
        require(play.value(Score) == 2 && play.covered() == 2 && play.sequence() == 3);
        require(!play.adopt(1, published, 3'000) && play.adopt(2, published, 3'000) && play.value(Score) == 1);

        partial::DeviceViews views(game, 5, 2);
        require(device.admit(views, published) == std::vector<Judged>{{1, Verdict::Applied}, {2, Verdict::Applied}});
        require(views.actual() == play.state() && views.sequence() == 3);
    }

    // A pausable game: its `E` and `C` records hold the session clock, here 100 s ahead of the game time.
    Game paused(views_logic, views_adapter);
    paused.record_creation();
    const auto later = [](std::uint64_t now) {
        return bayou::DeviceTime{
            .now = now, .game = static_cast<std::uint32_t>(now), .session = static_cast<std::uint32_t>(now + 100'000)};
    };
    Viewed device(paused, alone);
    auto& play = device.play;
    Published heard;
    heard.values[lights] = 1;
    play.interactions().published = &heard;

    // Busts at 1, 2, 3 and 4 s; the device's lights stay on. The fourth would raise score to 4 on the device.
    for (std::uint64_t second = 1; second <= 4; ++second)
        require(play.input("bust", later(second * 1000)) == Result::Applied);

    require(play.value(Ecto) == 4 && play.value(Score) == 3);

    // Drain at 10 to 14 s, one merged run.
    require(play.tick(later(9'500)) == 0);

    for (std::uint64_t second = 10; second <= 14; ++second)
        require(play.tick(later(second * 1000)) == 1);

    play.control(15'000);
    require(play.value(Ecto) == 9 && play.value(Late) == 5);

    // The committed lights: on for the first bust, off for the second. The device did not hear a pause from 102.5 s to
    // 103.5 s of the session clock nor one from 112 s to 113.5 s.
    struct Switching final : partial::Replay::Recorded {
        const std::size_t* index;

        explicit Switching(const std::size_t* index) : index(index) {}

        std::optional<std::uint64_t> global(std::uint32_t) const override {
            return *index == 1 ? 0 : 1;
        }
    };

    std::size_t index = 0;
    const Switching switching(&index);
    const std::array unheard{partial::DeviceViews::Pause{.from = 102'500, .to = 103'500},
                             partial::DeviceViews::Pause{.from = 112'000, .to = 113'500}};
    partial::DeviceViews views(paused, 5, 2);
    const auto judged = device.admit(views, switching, unheard, [&](std::size_t record) { index = record; });

    require(judged == std::vector<Judged>{{1, Verdict::Applied},
                                          {2, Verdict::Dropped},
                                          {3, Verdict::Skipped},
                                          {4, Verdict::Applied},
                                          {5, Verdict::Applied},
                                          {6, Verdict::Applied},
                                          {7, Verdict::Skipped},
                                          {8, Verdict::Skipped},
                                          {9, Verdict::Applied}});

    // The actual view is the device's; the should view counts two busts, the dropped one's merge and three drains.
    require(views.actual() == play.state());
    require(paused.value(views.should(), Score) == 2 && paused.value(views.should(), Late) == 4);

    // A responder's rule is judged under its ending's number: applied on the committed score 0, then, after the device
    // adopted a score of 0 while 3 stays committed, dropped as 90,000 more ecto breaks its bound there; the device kept
    // its own local writes.
    partial::DeviceViews answers(game, 5, 2);
    partial::LocalRecords::Bytes bytes;
    const partial::Report report{
        .transaction = 1, .role = bayou::TransactionRole::Responder, .acted = true, .sequence = 1, .counterpart = 7};
    const auto ending = report.encode();
    const partial::Outbox::Request request{.type = partial::Report::type, .data = {ending.begin(), ending.end()}};
    const Bytes accepted = copy(partial::LocalRecords::encode(request, bytes));
    const Bytes bust =
        copy(partial::LocalRecords::encode(partial::LocalRecords::Event{.code = 1, .values = Bytes{1}}, bytes));
    const Bytes zero = copy(
        partial::LocalRecords::encode(partial::LocalRecords::Adoption{.revision = 3, .values = Bytes{0, 0}}, bytes));
    std::vector<Judged> verdicts;

    for (const auto& record : {accepted, bust, bust, bust, zero, accepted}) {
        const auto out = answers.admit(record, heard);
        verdicts.insert(verdicts.end(), out.begin(), out.end());
    }

    require(verdicts == std::vector<Judged>{{1, Verdict::Applied},
                                            {2, Verdict::Applied},
                                            {3, Verdict::Applied},
                                            {4, Verdict::Applied},
                                            {5, Verdict::Dropped}});
    require(game.value(answers.actual(), Score) == 0 && game.value(answers.actual(), Ecto) == 5 &&
            game.value(answers.should(), Score) == 3);
}

/**
 * A full root's `RootViews`. A record is archived with what the root knew when it admitted it, so a restart judges it
 * the same though the singleton joined and a pause came later. A record that no longer applies, or a malformed `V`,
 * marks its device broken and changes nothing; the device's later records are admitted unjudged. A device not yet
 * listed is retried.
 */
void root_views() {
    namespace partial = bricks::tet::partial;
    using Result = partial::RootViews::Result;
    constexpr std::uint32_t lights = 131073;

    // The singleton's lights, published off.
    struct Off final : bayou::PublicationTraffic::Values {
        std::uint32_t revision() const override {
            return 1;
        }

        std::uint64_t value(const bayou::PublicationTraffic::Field&) const override {
            return 0;
        }
    };

    const Off off;
    const Alone alone;
    const auto load = [](std::size_t) {
        auto game = std::make_unique<Game>(views_logic, views_adapter);
        game->record_creation();
        return game;
    };
    const auto at = [](std::uint64_t second) {
        const auto ms = static_cast<std::uint32_t>(second * 1000);
        return bayou::DeviceTime{.now = ms, .game = ms, .session = ms};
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

    bricks::tet::Timeline timeline{._entries = {{.type = bricks::tet::TimelineEntry::start, .time = 0}}};
    const auto join = [&](bayou::PublicationTraffic& traffic, bool singleton) {
        traffic.join({.owner = 2, .mac = 2, .class_id = 1});

        if (singleton) {
            traffic.join({.owner = 3, .mac = 3, .class_id = 2});
            traffic.add({.owner = 3,
                         .values = &off,
                         .fields = {{.code = lights, .kind = bayou::PublicationTraffic::Kind::Global, .index = 1}},
                         .own = true});
        }
    };

    // Live: the first bust is admitted alone, judged on its recorded lights; then the singleton joins, and the second
    // is judged on its lights, off; then a pause from 4 s to 6 s, which the second fell in, comes.
    bayou::PublicationTraffic traffic;
    traffic.open({.epoch = 5});
    join(traffic, false);
    partial::RootViews live(5, load, traffic, [&]() -> const bricks::tet::Timeline& { return timeline; }, {});
    require(live.check(2, 1) == Result::Unlisted);
    live.add(2, 2, 0, {});
    std::vector<Bytes> archive;
    std::array<std::uint8_t, 2048> buffer{};

    const auto admit = [&](std::span<const std::uint8_t> record) {
        const auto archived = live.archive(2, record);
        archive.push_back(copy(*archived.encode(buffer)));
        live.admit(archived);
    };

    require(live.check(2, 1) == Result::Next && live.check(2, 2) == Result::Gap);
    admit(records[0]);
    join(traffic, true);
    admit(records[1]);
    timeline._entries.push_back({.type = bricks::tet::TimelineEntry::pause, .time = 4000});
    timeline._entries.push_back({.type = bricks::tet::TimelineEntry::start, .time = 6000});
    require(live.check(2, 1) == Result::Duplicate);

    const auto& judged = *live.device(2);
    require(judged.verdicts == std::array<std::uint32_t, 3>{1, 1, 0} && judged.broken.empty());

    // A record that no longer applies marks the device broken and changes neither view; its next is not judged.
    const auto actual = judged.views->actual();
    const auto should = judged.views->should();
    admit(Bytes{'Z'});
    admit(records[2]);
    require(!judged.broken.empty() && judged.admitted == 4 && judged.verdicts == std::array<std::uint32_t, 3>{1, 1, 0});

    // So does a malformed `V` of a host.
    const Bytes torn{'V', 1};
    live.add(4, 4, 0, {});
    archive.push_back(copy(*live.archive(4, torn).encode(buffer)));
    live.admit(partial::DeviceRecord::decode(archive.back()));
    require(live.device(4)->broken == "malformed visit record");
    require(judged.views->actual() == actual && judged.views->should() == should);

    // A restart: everyone has joined and the pause is known, yet the archive judges as before.
    bayou::PublicationTraffic restarted;
    restarted.open({.epoch = 5});
    join(restarted, true);
    partial::RootViews replayed(5, load, restarted, [&]() -> const bricks::tet::Timeline& { return timeline; }, {});
    replayed.add(2, 2, 0, {});
    replayed.add(4, 4, 0, {});

    for (const auto& bytes : archive)
        replayed.admit(partial::DeviceRecord::decode(bytes));

    const auto& again = *replayed.device(2);
    require(again.verdicts == judged.verdicts && again.broken == judged.broken && again.admitted == 4 &&
            again.views->actual() == actual && again.views->should() == should);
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
    containers();
    split_device();
    views();
    root_views();
    std::cout << "partial-root runtime JsGame on the golden package passed\n";
}
