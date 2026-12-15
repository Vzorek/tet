// JsGame in the partial-root runtime (of the format version), session on the golden package the TypeScript build pins
// (ts/test/partial-package.test.ts). See docs/architecture.md, step 4.

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/game/random.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/render_reads.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "support/payloads.hpp"
#include "support/recording_hardware.hpp"
#include "support/rendered.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
using bricks::tet::PackageIndex;

/// `logic` with `@FORMAT@` read as the build writes it in `configure`: this firmware's format version.
std::string versioned(std::string logic) {
    const std::string token = "@FORMAT@", version = std::to_string(bricks::tet::format_version);

    for (auto at = logic.find(token); at != std::string::npos; at = logic.find(token, at + version.size()))
        logic.replace(at, token.size(), version);

    return logic;
}

using Game = bayou::SessionGame;

using Entry = Game::Entry;
using Outcome = Game::Outcome;
using Bytes = std::vector<std::uint8_t>;
using bricks::tet::test::bytes;
using bricks::tet::test::rendered;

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
constexpr std::uint32_t carrying = 65538, best = 131074, points = 131075, picks = 65541;

// Player state words: param team, then carrying, cheer, finished, picks (name order), celebrate's due time, then its own
// LVar components: best, points at slots 0 and 1. A device's own Sum, picks, is a number field.
enum PlayerWord : std::size_t { Team, Carrying, Cheer, Finished, Picks, CelebrateDue, Best, PointsRed, PointsBlue };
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
    std::optional<std::int32_t> hp; ///< Shared value 0.

    std::optional<std::int32_t> shared(std::uint32_t) const override {
        return hp;
    }

    std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
        const auto found = lvars.find({code, slot});
        return found == lvars.end() ? 0 : found->second;
    }

    std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code,
                               const bayou::NeighborQuery&) const override {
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

    struct Start {
        std::uint32_t type;
        bricks::tet::DeviceId owner;
        Bytes data;
        std::uint32_t game_time;
        bool operator==(const Start&) const = default;
    };

    std::vector<Start> starts;
    std::vector<bricks::tet::shared::Part> shares;

    void share(const bricks::tet::shared::Part& part) override {
        shares.push_back(part);
    }

    void start(std::uint32_t type, bricks::tet::DeviceId owner, std::span<const std::uint8_t> data,
               std::uint32_t game_time) override {
        starts.push_back({type, owner, copy(data), game_time});
    }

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

/// The package says the format version, and each class's logic declared it; the class layout is the build's.
void layout(const Golden& golden) {

    const auto player = golden.load("player");
    const auto referee = golden.load("game");
    require(player->abi() == bricks::tet::format_version && referee->abi() == bricks::tet::format_version);
    require(player->field_count() == 6 && player->component_count() == 3);
    require(referee->field_count() == 1 && referee->component_count() == 2);

    const auto component = [](const Game& game, std::size_t index) { return game.component(index); };
    require(component(*player, 0).code == best && component(*player, 0).kind == bayou::LvarKind::Max);
    require(component(*player, 1).code == points && component(*player, 1).slot == 0 &&
            component(*player, 2).code == points && component(*player, 2).slot == 1 &&
            component(*player, 2).kind == bayou::LvarKind::Counter);
    require(component(*referee, 0).code == points && component(*referee, 1).slot == 1);
    require(player->field(Picks).code == picks && throws([&] { player->component(3); }));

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
    auto state = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = row});
    require(game.value(state, Team) == 1 && game.value(state, Finished) == 0 && game.value(state, Best) == 0 &&
            game.value(state, PointsBlue) == 0 && game.value(state, Picks) == 0);
    require(rendered(game, state) == "finished 0");

    std::array<std::uint8_t, Game::max_record_bytes> buffer{};
    const Game::RecordBytes out(buffer);
    Heard heard;
    heard.lvars[{points, 1}] = 4;

    // The event translation function gives an event its inputs; the device records its reads after them: the
    // neighbours' carrying. The points of its own team are an LVar, which no input reads exactly.
    heard.neighbours = 0;
    auto made = game.input("score", state, {.now = 10, .game = 10}, heard, out);
    require(made && made->entry == Entry::Event && made->code == score && made->values.size() == 6 && copy(made->values) == bytes({{120, 2}, {0}}));

    // Its guard reads the recorded sum: nobody near carries, so the event is refused and nothing changes.
    Emitted emitted;
    const auto before = state;
    require(game.execute(state, *made, {}, heard, emitted) == Outcome::Refused && state == before);

    heard.neighbours = 1;
    made = game.input("score", state, {.now = 20, .game = 20}, heard, out);
    require(made && copy(made->values) == bytes({{120, 2}, {1}}));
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
    const auto short_words = bytes({{120, 2}});
    require(game.execute(state, {.entry = Entry::Event, .code = score, .values = short_words}, {}, heard, emitted) ==
            Outcome::Refused);
    const auto out_of_range = bytes({{301, 2}, {1}});
    require(game.execute(state, {.entry = Entry::Event, .code = score, .values = out_of_range}, {}, heard, emitted) ==
            Outcome::Refused);

    // A contribution that would overflow its component fails the event and leaves the state as it was.
    auto full = state;
    game.assign(full, PointsBlue, 0xffffffffu);
    const auto kept = full;
    require(game.execute(full, {.entry = Entry::Event, .code = score, .values = recorded}, {}, heard, emitted) ==
                Outcome::Failed &&
            full == kept);

    // A device's own Sum is a field it adds to; a neighborhood field is set like a local one.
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
    auto state = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = row});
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
    require(!game.due(state, 5999) && game.due(state, 6000) == celebrate);
    const auto due = game.scheduled(celebrate, state, 6000, heard, out);
    require(due && due->entry == Entry::Event && due->code == celebrate && copy(due->values) == bytes({{6000}}));
    require(game.execute(state, *due, {}, heard, emitted) == Outcome::Applied);
    require(game.value(state, Cheer) == 1 && game.value(state, CelebrateDue) == 0 &&
            !game.due(state, 7000));

    // A timeline event outside its declared data is refused when session.
    auto other = game.initial({.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = row});
    const auto wrong = bytes({{7, 2}, {2000, 2}, {1, 1}});
    const auto refused = game.reaction(won, wrong, 5000, out);
    require(refused && game.execute(other, *refused, {}, heard, emitted) == Outcome::Refused &&
            game.value(other, Finished) == 0);
}

void referee_rules(const Golden& golden) {
    const auto owned = golden.load("game");
    auto& game = *owned;
    auto state = game.initial({.mac = {9, 9, 9, 9, 9, 9}, .session_seed = 42});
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
    auto open = game.initial({.mac = {9, 9, 9, 9, 9, 9}, .session_seed = 42});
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

/// A class records no creation times, and the pause byte has no pausable bit; a package of another format version is
/// refused.
void package_bytes(bricks::tet::Library& library, std::vector<std::uint8_t> bytes) {
    constexpr std::size_t version = 1;                // After 'G'.
    constexpr std::size_t pause = 1 + 2 + 2 + 14 + 4; // 'G', the version, str16 "partial-golden", revision.
    require(bytes[pause] == 0 && (bytes[version] | bytes[version + 1] << 8) == bricks::tet::format_version);

    require(!store(library, bytes).load("player")->records_creation());
    auto pausable = bytes;
    pausable[pause] = 1;
    require(throws([&] { bricks::tet::decode_package_index(pausable); }));

    for (const int other : {bricks::tet::format_version - 1, bricks::tet::format_version + 1}) {
        auto unknown = bytes;
        unknown[version] = static_cast<std::uint8_t>(other);
        require(throws([&] { bricks::tet::decode_package_index(unknown); }));
    }
}

/**
 * Atomic events (docs/storage.md) in the partial-root runtime: the guard and every
 * operand read the state before the event; writes apply in order, so a field written twice composes.
 */
void atomic_events() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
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
    Game game(versioned(logic), std::nullopt);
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
 * Byte state (docs/storage.md): a u8, a u16, a u32 and a device id
 * field packed little endian at offsets 0, 1, 3 and 7. A write past a number's range clamps to it,
 * as the clamped operations do; an id field takes the device's own id
 * whole, and its guard compares it.
 */
void widths() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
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
    Game game(versioned(logic), std::nullopt);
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
 * A request rule whose action branches (docs/compiler.md): after its own guard, the first of its arms whose
 * guard holds runs, and none refuses it; the guard phase alone answers the rule's own guard. A branched reaction's
 * arms are its own.
 */
void branched_rules() {
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, @FORMAT@);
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
    Game game(versioned(logic), std::nullopt);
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

    // A guard of an arm that throws stops the game, as the rule's own does.
    auto throwing = logic;
    throwing.replace(throwing.find("n.read(0) === 1"), 15, "boom()");
    Game thrower(versioned(throwing), std::nullopt);
    state = thrower.initial();
    std::optional<bricks::tet::Error> error;

    try {
        thrower.execute(state, {.entry = Entry::Request, .code = 1}, {}, heard, emitted);
    } catch (const bricks::tet::HardError& thrown) {
        error = thrown.code();
    } catch (const std::runtime_error&) {
    }

    require(error == bricks::tet::Error::Logic);

    // So does one that does not finish: past its second (docs/screens.md), wherever it runs, and not at once.
    auto endless = logic;
    endless.replace(endless.find("n.read(0) === 1"), 15, "spin(0) === 1");
    endless.replace(endless.find("(function(n) {"), 14, "(function(n) { function spin(i) { for (;;) i++; }");
    Game spinner(versioned(endless), std::nullopt);
    state = spinner.initial();
    error.reset();
    const auto began = std::chrono::steady_clock::now();

    try {
        spinner.execute(state, {.entry = Entry::Request, .code = 1}, {}, heard, emitted);
    } catch (const bricks::tet::HardError& thrown) {
        error = thrown.code();
    }

    const auto took = std::chrono::steady_clock::now() - began;
    require(error == bricks::tet::Error::Logic && took >= std::chrono::milliseconds(900) && took < std::chrono::seconds(5));

    auto broken = logic;
    broken.replace(broken.find("n.arm(2, 4, 2)"), 14, "n.arm(1, 4, 2)"); // An event's arms are events.
    require(throws([&] { Game(versioned(broken), std::nullopt); }));
}

/**
 * Under "liveCorrections" (ABI 1) a merge's arms are tested within it: one that reads a container past its size does not hold and
 * the next runs, but an action that reads past it fails (full_root_schwi_tests has a reaction's arms).
 */
void arms_past_a_container() {
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1);
            n.field([0, 0, 100, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
            n.field([3, 4, 0, 14, 0, 1], 1);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.event(2, false, 0, 255, 0, 255, 0);
            function holds(guard) { return n.read(0, 4) && guard; }
            n.install(function(event, phase) {
                if (phase === 0) return false;
                if (event === 2) n.set(0, n.read(0, 2, 0));
                else if (holds(n.read(0, 2, 0) === 0)) n.set(0, 50);
                else if (true) n.set(0, 7);
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(versioned(logic), std::nullopt);
    auto state = game.initial();
    const auto app = game.application();

    app.reconcile(state, Game::Payload{1, 0}, {});
    require(game.value(state, 0) == 7);
    app.reconcile(state, Game::Payload{2, 0}, {});
    require(game.value(state, 0) == 7);
}

/**
 * A device's class and one it hosts in one engine (docs/architecture.md): each keeps its own
 * registrations, state and adapter whichever runs, one that does not load leaves the others whole, and they run on
 * once it is gone.
 */
void shared_engine() {
    const auto logic = [](int step) {
        return R"(
            (function(n) {
                n.configure(true, )" +
               std::to_string(step) + R"(, @FORMAT@);
                n.field([0, 0, 100, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
                n.event(1, true, 0, 255, 0, 255, 0);
                n.install(function(event, phase) { if (phase !== 0) n.add(0, )" +
               std::to_string(step) + R"(); return true; });
            })(__mjaculusModules["tet-bayou"]);
        )";
    };
    const auto adapter = [](const std::string& name) {
        return R"(
            (function(n) {
                n.adapter(function(event) { return event === ")" +
               name + R"(" ? [1] : []; });
                n.renderer(function(event, api) { api.text(")" +
               name + R"( " + n.read(0)); });
            })(__mjaculusModules["tet-bayou"]);
        )";
    };
    const auto engine = std::make_shared<bayou::JsEngine>(Game::arena_bytes);
    const auto load = [&](const std::string& code, const std::string& name) {
        return std::make_unique<Game>([=] { return versioned(code); }, [=] { return adapter(name); }, engine);
    };
    auto guest = load(logic(1), "guest");
    auto host = load(logic(10), "host");
    auto guest_state = guest->initial(), host_state = host->initial();
    Heard heard;
    Emitted emitted;
    const auto run = [&](Game& game, Game::State& state) {
        return game.execute(state, {.entry = Entry::Event, .code = 1}, {}, heard, emitted) == Outcome::Applied;
    };

    for (int i = 0; i < 3; ++i)
        require(run(*guest, guest_state) && run(*host, host_state));

    require(guest->value(guest_state, 0) == 3 && host->value(host_state, 0) == 30);
    std::array<std::uint8_t, Game::max_record_bytes> buffer{};
    require(guest->input("guest", guest_state, {}, heard, buffer) && !guest->input("host", guest_state, {}, heard, buffer));
    require(host->input("host", host_state, {}, heard, buffer) && !host->input("guest", host_state, {}, heard, buffer));
    require(rendered(*guest, guest_state) == "guest 3" && rendered(*host, host_state) == "host 30");

    require(throws([&] { load("throw 1;", "broken"); }));
    require(run(*guest, guest_state) && run(*host, host_state));

    require(run(*guest, guest_state));
    guest.reset();
    require(run(*host, host_state) && host->value(host_state, 0) == 50);
}

/// The table of values of devices is checked as the logic registers it: a table that the build never makes is refused, since
/// `shared::Devices` would read it out of bounds.
void devices_table_checked() {
    const auto engine = std::make_shared<bayou::JsEngine>(Game::arena_bytes);
    const auto load = [&](const std::string& fields) {
        const std::string code = R"(
            (function(n) {
                n.configure(true, 1, @FORMAT@);
                n.field([0, 0, 100, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
                )" + fields + R"(
                n.event(1, true, 0, 255, 0, 255, 0);
                n.install(function() { return true; });
            })(__mjaculusModules["tet-bayou"]);
        )";
        const std::string adapter = R"(
            (function(n) { n.adapter(function() { return []; }); })(__mjaculusModules["tet-bayou"]);
        )";
        return std::make_unique<Game>([=] { return versioned(code); }, [=] { return adapter; }, engine);
    };

    require(!throws([&] { load("n.field([1, 0, 0, 1], 4); n.field([1, 1, 0, 255], 4); n.field([0, 1, 0, 1, 0, 1, 1], 5);"); }));
    // A class's fields apart from each other.
    require(throws([&] { load("n.field([1, 0, 0, 1], 4); n.field([2, 0, 0, 1], 4); n.field([1, 1, 0, 1], 4);"); }));
    // Bounds upside down, or past an i32.
    require(throws([&] { load("n.field([1, 0, 5, 1], 4);"); }));
    require(throws([&] { load("n.field([1, 0, 0, 4294967295], 4);"); }));
    // More than four bytes of a class.
    require(throws([&] { load("n.field([1, 0, 0, 100000], 4); n.field([1, 1, 0, 1], 4);"); }));
    // A count of a class with no fields, of another class's field, or tested by a field past the table.
    require(throws([&] { load("n.field([0, 3, 0, 0], 5);"); }));
    require(throws([&] { load("n.field([1, 0, 0, 1], 4); n.field([2, 0, 0, 1], 4); n.field([1, 1, 1, 0], 5);"); }));
    require(throws([&] { load("n.field([1, 0, 0, 1], 4); n.field([0, 1, 0, 1, 7, 0, 1], 5);"); }));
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
            n.configure(false, 1, @FORMAT@);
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
    Game game(versioned(logic), std::nullopt);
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
 * Containers (docs/storage.md): a ring of 3 four-bit numbers at byte 1, a stack of 2 device ids at
 * byte 3 and an array of 3 six-bit numbers, all 7 at first, at byte 15, packed from bit 0, the all-ones pattern an
 * empty slot. A full ring drops its oldest element, a full stack or empty one fails the action, a read past the size
 * refuses the guard, and a device adapter reads past it as undefined.
 */
void containers() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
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
            n.renderer(function(event, api) {
                api.text(n.read(0, 0, 0) + " " + n.read(0, 1, 2) + " " + n.read(1, 2, 0) + " " + n.read(2, 3, 60));
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(versioned(logic), adapter);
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
    require(rendered(game, state) == "3 8 undefined false");

    // A full stack refuses the push; popping an empty one fails.
    require(run(3) == Outcome::Applied && run(3) == Outcome::Applied && run(3) == Outcome::Failed);
    require(state[3] == 0x23 && state[8] == 0x89 && state[9] == 0x23);
    require(run(4) == Outcome::Applied && run(4) == Outcome::Applied && run(4) == Outcome::Failed);

    // The array's writes compose; 63 is its empty pattern, outside 0..60.
    require(run(5) == Outcome::Applied && run(6) == Outcome::Failed);
    require(rendered(game, state) == "3 8 undefined true");

    // A cleared ring has no last element.
    require(run(7) == Outcome::Applied && state[1] == 0xff && state[2] == 0xff && run(2) == Outcome::Refused);
}

/// The `game` object the runtime makes for a device adapter of the class's tables, and the poll function's hardware.
void adapter_game() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
            n.field([0, 0, 100, 0, 5, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 1, 0, 1, 0, 2, 0, 0, 1, 1, 1]);
            n.field([3, 4, 0, 14, 0, 2], 0);
            n.physical(0, 0, 100);
            n.physical(1, 0, 1);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.event(2, false, 0, 255, 0, 255, 0);
            n.captureDefinition(2, 1, 0, 255, 1, 1);
            n.install(function(event, phase) {
                if (phase !== 0) n.set(0, 9, 0);
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            var tables = "events\tgo\t1\nevents\tscore\t2\nlocal\tgold\t0\t0\nlocal\topen\t1\t1\nlocal\tseen\t0\t2\n" +
                "params\tprice\t0\t0\nphysical\tbattery\ttrigger";
            var game = n.game(tables), reads = {};
            var adapter = {
                last: "none",
                on: {
                    go: function() { return game.events.go(); },
                    score: function() { return game.events.score(7); },
                    bad: function() { return game.events.score(); },
                    write: function(now) { adapter.last = "write" + now; game.state.local.seen.append(1); },
                    none: 1
                },
                render: function(event, api) {
                    var s = game.state.local;
                    api.text([this.last, s.gold.get(), s.open.get(), game.params.price.get(), s.seen.size(), s.seen.at(0),
                            s.seen.last(), s.seen.has(9), game.time.get(), typeof n.set, typeof s.seen.append].join(" "));
                }
            };
            n.adapter(adapter.on);
            n.renderer(adapter.render, adapter);
            n.poller(function(now, hardware) {
                return { trigger: now > 1, battery: now === 3 ? hardware.read("none") : now === 4 ? "x" : hardware.read("battery") };
            }, tables);
        })(__mjaculusModules["tet-bayou"]);
    )";
    const struct : bricks::tet::Sensors {
        std::uint32_t version() const override {
            return 0;
        }
        std::optional<std::int32_t> reading(std::string_view name) const override {
            return name == "battery" ? std::optional(142) : std::nullopt;
        }
    } sensors;
    const auto fails = [](const auto& call, std::string_view what) {
        try {
            call();
        } catch (const std::exception& error) {
            return std::string_view(error.what()).find(what) != std::string_view::npos;
        }
        return false;
    };

    Game game(versioned(logic), adapter);
    auto state = game.initial();
    require(rendered(game, state, {.game = 70}) == "none 5 true 5 0   false 70 undefined undefined");

    Heard heard;
    std::array<std::uint8_t, Game::max_record_bytes> out{};
    const auto input = [&](const char* event) { return game.input(event, state, {.now = 4}, heard, Game::RecordBytes(out)); };
    const auto go = input("go");
    require(go && go->code == 1 && go->values.empty());
    const auto score = input("score");
    require(score && score->code == 2 && copy(score->values) == Bytes{7});
    // Only a handler of the adapter's own.
    require(!input("other") && !input("toString") && !input("none"));
    require(fails([&] { input("bad"); }, "wrong number of inputs"));
    require(fails([&] { input("write"); }, "not a function"));

    Emitted emitted;
    require(game.execute(state, {.entry = Entry::Event, .code = 1}, {}, heard, emitted) == Outcome::Applied);
    require(rendered(game, state, {.game = 80}) == "write4 5 true 5 1 9 9 true 80 undefined undefined");

    // A reading past its field's range is at its end; a flag is 1.
    std::array<std::uint32_t, 2> words{};
    game.poll(2, sensors, words);
    require(words[0] == 100 && words[1] == 1);
    require(fails([&] { game.poll(3, sensors, words); }, "no reading none"));
    require(fails([&] { game.poll(4, sensors, words); }, "no number for battery"));
}

/**
 * A device adapter's entries of a `keyed` value of the game (docs/screens.md): `teams`, named by the setup's list 77,
 * and `bases`, named red and blue, both read from one LVar of three slots, code 131075, as this device heard it; and the
 * param `team`, one of list 77; and the shared Flag `lit`, a boolean. Without the setup's names, the entries are the
 * room's, by index, and the param has no name; with them, the setup's. Then the console's state of the adapter's last line.
 */
void adapter_entries() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
            n.field([0, 0, 3, 0, 1, 0, 1, 0, 0, 1, 1, 0]);
            n.target([0, 0, 4294967295, 0, 0, 0, 131075, 1, 0, 4, 0, 0], 2, 3, false);
            n.field([3, 0, 0, 1], 3);
            n.install(function() { return true; });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const auto adapter_of = [](const std::string& render) {
        return R"(
            (function(n) {
                var game = n.game("params\tteam\t0\t0\t77\nentries\tteams\t3\t77\nentry\tteams\tpoints\t0\t3\n" +
                    "entries\tbases\t3\t0\tred\tblue\nentry\tbases\tpoints\t0\t3\nnamed\tbases\tblue\nglobal\tlit\t0\t6");
                n.adapter({});
                n.renderer(function(event, api) {
                    var teams = game.state.global.teams, bases = game.state.global.bases;
                    api.text()" + render + R"();
                });
            })(__mjaculusModules["tet-bayou"]);
        )";
    };
    struct Names {
        std::uint32_t key;
        std::vector<std::string> names;
    };
    Heard heard;
    heard.lvars[{131075, 1}] = 5;
    heard.lvars[{131075, 2}] = 7;
    heard.hp = 3;
    const auto shown = [&](Game& game) {
        auto text = std::make_shared<std::string>();
        game.bind([text](bricks::tet::RenderApi& api) {
            api.method("text", [text](std::string value) { *text = std::move(value); });
        });
        game.render(game.initial(), {}, {}, {}, 0, &heard);
        return *text;
    };

    const auto listed = R"((function() {
        var list = [], entries = teams.entries();
        for (var i = 0; i < entries.length; ++i)
            list.push(entries[i].name + ":" + entries[i].index + ":" + entries[i].value.points.get());
        return [list.join(","), teams.get(1).points.get(), bases.blue.points.get(), bases.get("red").points.get(),
            bases.entries().length, typeof bases.Foxes, game.params.team.get(), game.params.team.name(),
            game.state.global.lit.get()].join(" ");
    })())";
    Game game(versioned(logic), adapter_of(listed));
    require(shown(game) == "0:0:0,1:1:5,2:2:7 5 5 0 2 undefined 1  true");

    // Only the lists the adapter reads are kept: 78 is nobody's.
    game.setup_names(std::vector<Names>{{78, {"A", "B", "C"}}, {77, {"Foxes", "Owls"}}});
    require(shown(game) == "Foxes:0:0,Owls:1:5 5 5 0 2 undefined 1 Owls true");

    // The console's state: every value its last line names, read or not; LVars only as heard.
    heard.lvars[{131075, 0}] = 9;
    Game console(versioned(logic), adapter_of(listed) + "//tet-state team:0:0 points:0:3\n");
    require(console.state_text(console.initial(), &heard) == "team=1 points=9" && console.state_text(console.initial()) == "team=1");

    // A key past the setup's entries, or a name it lacks, stops the render.
    const auto fails = [&](const std::string& key) {
        Game other(versioned(logic), adapter_of("\"\" + teams.get(" + key + ").points.get()"));
        other.setup_names(std::vector<Names>{{77, {"Foxes", "Owls"}}});
        try {
            shown(other);
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    require(!fails("1") && !fails("\"Owls\"") && fails("2") && fails("\"Bears\"") && fails("0.5"));
}

/// The shared value `lights` of `views_logic` as a device shows it, `on` or off.
bricks::tet::shared::Held lights(bool on) {
    const std::array slots{
        bricks::tet::shared::Slot{.kind = bricks::tet::shared::Kind::Latest, .initial = on, .low = 0, .high = 1}};
    return bricks::tet::shared::Held(slots);
}

/// Nobody else plays.
struct Alone final {};

/**
 * A device of a game with a full root in the default mode on `LocalPlay` (docs/full-root.md):
 * local `ecto`, global `score` (at most 3) and `late`. `bust` adds to ecto and score; `copy`, guarded on score, sets
 * late to score, adds to score and to ecto. The device is the only writer of its global fields: a global write that
 * breaks a bound clamps to it and the event applies, and a restart shows the same.
 */
void global_device() {
    namespace partial = bricks::tet::partial;
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, @FORMAT@);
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

    Game game(versioned(logic), adapter);
    esp_partition_t flash(16 * 4096);
    bricks::tet::DeviceJournal journal(&flash);
    require(journal.start_session(Bytes{1}));
    const Alone alone;
    partial::StateCarrier carrier([] { return std::uint64_t{3}; }, {}, {});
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
 * Random captures on `LocalPlay` (docs/compiler.md): `hit` draws a damage of 5 to 20 and a list of three loot
 * values of 1 to 10, and stores the damage and the list's first and last elements. Each draw is `capture_word` keyed by
 * the session, the device, the event's sequence, the capture and the element, so a restart replays the same values.
 */
void random_draws() {
    namespace partial = bricks::tet::partial;
    const std::string logic = R"(
        (function(n) {
            n.configure(true, 1, @FORMAT@);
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
    constexpr std::uint32_t session = 5;
    constexpr bricks::tet::DeviceId owner = 0x02'00'00'00'12'34;
    // The draw of `element` of capture `code` in the event with `sequence`, as LocalPlay keys it.
    const auto drawn = [](std::uint32_t sequence, std::uint32_t code, std::uint32_t element, std::uint32_t min,
                          std::uint32_t max) {
        const bayou::ExecutionContext context{.id = {.origin = static_cast<bayou::Origin>(owner), .sequence = sequence},
                                              .epoch = session,
                                              .origin_identity = owner,
                                              .owner_identity = owner};
        return bayou::detail::bounded_capture(bayou::detail::capture_word(context, 1, code, element), min, max);
    };

    Game game(versioned(logic), adapter);
    esp_partition_t flash(16 * 4096);
    bricks::tet::DeviceJournal journal(&flash);
    require(journal.start_session(Bytes{1}));
    const Alone alone;
    partial::StateCarrier carrier([] { return std::uint64_t{3}; }, {}, {});
    partial::Outbox outbox;
    partial::LocalPlay play(game, journal, carrier, outbox);
    play.open(session, owner);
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
    play.open(session, owner);
    require(play.sequence() == 3 && holds(2));
}

/**
 * The full-root class of `views`: local `ecto` (a u16), global `score` (at most 3) and `late`. `bust` reads the
 * shared value `lights` with `observe.global`, guarded on it, and adds to ecto and score; `copy`, guarded on score, sets
 * late to score and adds to score and ecto; the `drain` tick adds to ecto and late every second. Its reaction to
 * timeline event 1 branches: on a score it adds to ecto, else to score; its rule as the responder of transaction 1 adds one
 * ecto and 30,000 for each point of score.
 */
const std::string views_logic = R"(
    (function(n) {
        n.configure(true, 1, @FORMAT@);
        n.field([0, 0, 65535, 0, 0, 0, 65537, 0, 0, 1, 2, 0]);
        n.field([1, 0, 3, 0, 0, 0, 65538, 0, 0, 3, 1, 2]);
        n.field([2, 0, 255, 0, 0, 0, 65539, 0, 0, 3, 1, 3]);
        n.field([4, 0, 0, 1], 3);
        n.transaction(1, 2, 0, 5000, 0);
        n.event(1, true, 0, 255, 0, 255, 0);
        n.observe(1, 1, 0, 1, 8, 0, 0, 0);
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
            if (event === 8) n.add(0, 1 + n.read(1) * 30000);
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

    Viewed(Game& game, const auto&)
        : carrier([] { return std::uint64_t{3}; }, {}, {}), play(game, journal, carrier, outbox) {
        require(journal.start_session(Bytes{1}));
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
 * A full root's view of a device of `views_logic` (docs/full-root.md). Random play
 * (busts and copies while the lights go on and off, merged drain runs, timeline events, restarts) replays into a view
 * equal to the device's state. A responder's rule replays as
 * the device ran it, whatever the root heard published since.
 */
void views() {
    namespace partial = bricks::tet::partial;
    using Result = partial::LocalPlay::Result;
    enum Word : std::size_t { Ecto, Score };
    const std::array shown{lights(false), lights(true)};

    Game game(versioned(views_logic), views_adapter);
    const Alone alone;
    const auto at = [](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };

    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        Viewed device(game, alone);
        auto& play = device.play;
        play.interactions().shared_values = &shown[0];
        play.snapshot_every = 7;
        play.open(5, 2);
        std::mt19937 random(seed);
        std::uint64_t now = 0;

        for (int step = 0; step < 300; ++step) {
            now += 200 + random() % 1300;
            play.tick(at(now));
            const auto action = random() % 10;

            if (action <= 1) {
                play.interactions().shared_values = &shown[random() % 2];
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
        partial::DeviceView view(game, 5, 2);
        device.admit(view);
        play.open(5, 2);
        require(view.actual() == live && play.state() == live && view.sequence() == sequence);
    }

    // A responder's rule, applied twice: once on score 0 and once on score 3, which makes its 90,001 ecto break the
    // bound on the device, so it never acted there; the view replays both as the device ran them.
    partial::DeviceView answers(game, 5, 2);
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
        copy(partial::LocalRecords::encode(partial::LocalRecords::Event{.code = 1, .values = Bytes{1}, .write = 0}, bytes));

    for (const auto& record : {ending(true), bust, bust, bust, ending(false)})
        answers.admit(record);

    require(game.value(answers.actual(), Score) == 3 && game.value(answers.actual(), Ecto) == 4 &&
            answers.sequence() == 6 && answers.covered() == 4);
}

/**
 * A full root's `RootViews`. A record is archived as sent, so a restart replays the same views. A record that no longer
 * applies, or a malformed `V`, marks its device broken and changes nothing; the device's later records are admitted
 * and not applied. A device not yet listed is retried.
 */
void root_views() {
    namespace partial = bricks::tet::partial;
    using Result = partial::RootViews::Result;

    const Alone alone;
    const auto load = [](std::size_t) { return std::make_unique<Game>(versioned(views_logic), views_adapter); };
    const auto at = [](std::uint64_t second) {
        const auto ms = static_cast<std::uint32_t>(second * 1000);
        return bayou::DeviceTime{.now = ms, .game = ms};
    };

    // Three busts, each heard the lights on.
    auto game = load(0);
    Viewed device(*game, alone);
    const auto shown = lights(true);
    device.play.interactions().shared_values = &shown;

    for (const std::uint64_t second : {1, 5, 7})
        require(device.play.input("bust", at(second)) == partial::LocalPlay::Result::Applied);

    std::vector<Bytes> records;
    device.journal.records(
        [&](const bricks::tet::DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            records.push_back(copy(bytes));
            return true;
        });
    require(records.size() == 3);

    partial::RootViews live(5, load, {});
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
    partial::RootViews replayed(5, load, {});
    replayed.add(2, 2, 0, {});
    replayed.add(4, 4, 0, {});

    for (const auto& bytes : archive)
        replayed.admit(partial::DeviceRecord::decode(bytes));

    const auto& again = *replayed.device(2);
    require(again.broken == viewed.broken && again.admitted == 4 && again.view->actual() == actual);
    require(replayed.device(4)->broken == live.device(4)->broken);
}

/// Input "score30" is event `score` with amount 30.
const std::string played_adapter = R"(
    (function(n) {
        var codes = { arm: 2, claim: 4, score: 6 };
        n.adapter(function(event) {
            for (var name in codes)
                if (event.indexOf(name) === 0) return [codes[name], Number(event.slice(name.length))];
            return [];
        });
    })(__mjaculusModules["tet-bayou"]);
)";

/// The partial-callbacks example (docs/screens.md): what a callback's api sends, pushes, starts and
/// schedules, clamped, and its LVar writes, on the runtime's mQuickJS.
void callbacks(const char* directory) {
    using Message = Emitted::Message;
    const auto package = bricks::tet::test::read_package(directory, "partial-callbacks");
    const auto index = bricks::tet::decode_package_index(package);
    const auto code = [&](PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto load = [&](const char* name) {
        return bayou::load_class<Game>(index, code, *index.find_class(name), std::nullopt, Game::arena_bytes);
    };
    // Event codes and state words in name order, the components last.
    enum : std::uint32_t { alarm = 1, arm, buy, claims, look, scores, unknown, wrong };
    enum : std::size_t { alarms, gold, due, found, total };
    const auto player = load("player");
    auto state = player->initial();
    Heard heard;
    Emitted emitted;
    const auto run = [&](std::uint32_t event, const Bytes& values) {
        emitted = {};
        return player->execute(state, {.entry = Entry::Event, .code = event, .values = values}, {}, heard, emitted);
    };
    const auto stops = [&](std::uint32_t event, const Bytes& values) {
        const auto before = state;
        try {
            run(event, values);
        } catch (const bricks::tet::HardError& failure) {
            return failure.code() == bricks::tet::Error::Logic && state == before;
        }

        return false;
    };

    // send: a list's numbers are clamped to 0..9 and rounded down; two requests in one event; then one past its bound.
    require(run(claims, bytes({{40, 1}, {0, 4}})) == Outcome::Applied);
    require(emitted.requests == std::vector<Message>{{1, bytes({{40, 1}, {1, 1}, {9, 1}})}});
    require(run(claims, bytes({{150, 1}, {0, 4}})) == Outcome::Applied && player->value(state, gold) == 0);
    require(emitted.requests ==
            std::vector<Message>{{1, bytes({{100, 1}, {1, 1}, {9, 1}})}, {1, bytes({{1, 1}, {0, 1}, {0, 1}})}});
    // Data with a name missing is Error::Logic, and the state is unchanged.
    require(stops(wrong, bytes({{1, 1}, {0, 4}})) && emitted.requests.empty());
    // As is a name the package does not have.
    require(stops(unknown, bytes({{0, 4}})));

    // schedule, from the event's recorded game time, at least 1 s; the scheduled event; cancel.
    require(run(arm, bytes({{20, 1}, {5000, 4}})) == Outcome::Applied && player->value(state, due) == 7000);
    require(run(alarm, bytes({{6999, 4}})) == Outcome::Refused);
    require(run(alarm, bytes({{7000, 4}})) == Outcome::Applied && player->value(state, alarms) == 1 &&
            player->value(state, due) == 0);
    require(run(arm, bytes({{1, 1}, {5000, 4}})) == Outcome::Applied && player->value(state, due) == 6000);
    require(run(arm, bytes({{0, 1}, {5500, 4}})) == Outcome::Applied && player->value(state, due) == 0);

    // A transaction starts with the neighbor bound on the event, which records only its id. Nothing starts without one,
    // or when its request's condition, a callback, fails.
    state = player->initial();
    require(run(buy, bytes({{0xabcdef, 6}, {900, 4}})) == Outcome::Applied);
    require(emitted.starts == std::vector<Emitted::Start>{{1, 0xabcdef, {}, 900}});
    require(run(buy, bytes({{0, 6}, {900, 4}})) == Outcome::Refused && emitted.starts.empty());
    require(player->assign(state, gold, 10));
    require(run(buy, bytes({{0xabcdef, 6}, {900, 4}})) == Outcome::Refused && emitted.starts.empty());
    state = player->initial();

    // Two LVars in one callback, and two writes of one: mQuickJS refuses array holes, which an index once made.
    require(run(scores, bytes({{30, 1}, {900, 4}})) == Outcome::Applied && player->value(state, found) == 1 &&
            player->value(state, total) == 31);

    // Reads: what the neighbor advertised, the device's own id and the game time, then a transaction's other side.
    const auto looks = [&](std::uint8_t open, bricks::tet::DeviceId self) {
        state = player->initial();
        const auto values = bytes({{0xabcdef, 6}, {open, 1}, {3500, 4}});
        require(player->execute(state, {.entry = Entry::Event, .code = look, .values = values},
                                {.owner_identity = self}, heard, emitted) == Outcome::Applied);
        return player->value(state, alarms);
    };
    require(looks(1, 7) == 3 && looks(0, 7) == 0 && looks(1, 0xabcdef) == 0);
    require(player->execute(state, {.entry = Entry::Settled, .code = 1, .values = {}}, {}, heard, emitted) ==
                Outcome::Applied &&
            player->value(state, gold) == 15);

    // The stall's half: exact, so a write past its till's 100 fails, where an event's would clamp; it keeps who paid.
    // Its words in name order: open, partner, till.
    const auto stall = load("stall");
    auto other = stall->initial();
    const auto answers = [&](bool exact) {
        return stall->execute(other, {.entry = Entry::Respond, .code = 1, .values = {}},
                              {.counterpart = 0xabcdef, .exact = exact}, heard, emitted);
    };

    for (int i = 0; i < 20; ++i)
        require(answers(true) == Outcome::Applied);

    require(stall->value(other, 1) == 0xabcdef);
    const auto till = [&] { return stall->value(other, 2); };
    require(till() == 100 && answers(true) == Outcome::Failed && till() == 100);
    require(answers(false) == Outcome::Applied && till() == 100);

    // A device's records replay alike at boot and in a root's view of it, whatever order its events came in.
    namespace partial = bricks::tet::partial;
    const Alone alone;

    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        const auto logic = code(index.logic_range(*index.find_class("player")));
        Game played(logic, played_adapter);
        Viewed device(played, alone);
        std::mt19937 random(seed);
        std::uint64_t now = 0;

        for (int step = 0; step < 100; ++step) {
            now += 200 + random() % 1300;
            const bayou::DeviceTime time{.now = now, .game = static_cast<std::uint32_t>(now)};
            const char* names[]{"arm", "score", "claim"};
            device.play.due(time);
            device.play.input(names[random() % 3] + std::to_string(random() % 200), time);

            if (random() % 10 == 0)
                device.play.open(5, 2);
        }

        const auto live = device.play.state();
        partial::DeviceView view(played, 5, 2);
        device.admit(view);
        device.play.open(5, 2);
        require(device.play.sequence() > 40 && view.actual() == live &&
                device.play.state() == live);
    }

    // push, from the root's rule, past a threshold and clamped.
    const auto base = load("game");
    auto root = base->initial();
    const auto claim = [&] {
        emitted = {};
        const auto values = bytes({{60, 1}, {1, 1}, {2, 1}});
        return base->execute(root, {.entry = Entry::Request, .code = 1, .values = values}, {}, heard, emitted);
    };
    require(claim() == Outcome::Applied && emitted.timeline_events.empty());
    require(claim() == Outcome::Applied && emitted.timeline_events == std::vector<Message>{{1, bytes({{50, 1}})}});

    // The same rule reads an environment counter, which the root records as read.
    root = base->initial();
    require(claim() == Outcome::Applied && emitted.timeline_events.empty() && emitted.reads.size() == 1);
    heard.lvars[{emitted.reads[0][0], 0}] = 500;
    root = base->initial();
    require(claim() == Outcome::Applied && emitted.timeline_events.size() == 1 && emitted.reads[0][2] == 500);
}

constexpr auto copier_logic = R"(
    (function(api) {
        var table = "m\tlocal\tlog\t4\tgold\t0\tfriend\t16\thits\t2\tbadge\t11\nm\tglobal\tround\t8\n" +
            "m\tneighborhood\tseen\t32\nm\tparams\tteam\t25\ns\tbest\t2\t1\tmarks\t3\t1\tshut\t2\t0\n" +
            "e\tschedule\tlater\t0\t0\nc\tlocal,global,neighborhood,params\t-\n" +
            "c\tlocal,inputs\t0\tinputs.both\t1\t2\t1\tinputs.deep.one\t2\t1\t0\tinputs.single\t3\t1\t1";
        // What the event does to the parts, the store's mode, then.
        function run(mode, change) {
            var parts = api.load(mode, 0);
            change(parts.local, parts.global, parts.params, parts);
            api.store(parts, mode, 0);
            return true;
        }
        api.configure(true, 1, @FORMAT@);
        api.field([0, 5, 1000, 0, 10, 0, 65537, 0, 0, 1, 2, 0]);
        api.field([1, 0, 9, 0, 0, 0, 65538, 0, 0, 3, 1, 2]);
        api.field([2, 0, 4294967295, 0, 0, 0, 65539, 0, 0, 1, 6, 3]);
        api.field([3, 0, 1, 0, 1, 0, 65540, 0, 1, 1, 1, 9]);
        api.field([4, 0, 9, 0, 2, 0, 65543, 0, 0, 2, 1, 10]);
        // An array of two, of 4 bits each, full of 7.
        api.field([2, 4, 0, 14, 7, 11], 2);
        api.target([0, 0, 4294967295, 0, 0, 0, 65541, 0, 0, 1, 4, 12], 2, 1, true);
        api.target([1, 0, 1, 0, 0, 0, 65542, 0, 0, 1, 1, 16], 0, 1, true);
        api.target([2, 0, 50, 0, 0, 0, 65544, 1, 0, 4, 1, 17], 1, 1, true);
        api.target([3, 0, 4294967295, 0, 0, 0, 65545, 1, 0, 4, 4, 18], 2, 1, true);
        var same = function() {};
        var cases = [
            [0, function(l, g, i, p) {
                if (l.gold !== 10 || l.friend !== 0 || l.hits !== 0 || l.badge !== false || g.round !== 0 ||
                    i.team !== true || l.log.size() !== 2 || l.log.at(1) !== 7 || !l.log.has(7) || l.log.pop) throw Error("read");
                l.gold += 7.9; l.friend = 281474976710655; l.hits = 3.5; l.badge = 1; g.round = 4;
                if (p.neighborhood.seen !== 2) throw Error("read"); p.neighborhood.seen = 12; }],
            [0, function(l, g) { l.gold = -1; g.round = 99; l.friend = -5; }],
            [0, function(l) { l.gold = Infinity; l.hits += 0; }],
            [7, same], [2, function(l) { l.gold = 6; }], [2, function(l) { l.hits = 9; }],
            [1, function(l, g) { l.gold = 6; l.hits = 4; }], [1, function(l, g) { g.round = 1; }],
            [4, function(l) { l.gold = 6; }], [4, function(l) { l.hits = 9; }], [4, function(l) { l.badge = true; }],
            [0, function(l, g, i) { i.team = false; }], [0, function(l) { l.gold = "7"; }],
            [0, function(l) { l.gold = NaN; }], [0, function(l) { l.friend = "x"; }],
            // A transaction's rule may write a neighborhood field.
            [1, function(l, g, i, p) { p.neighborhood.seen = 1; }], [0, function(l) { l.gold = undefined; }],
            [0, function(l) { l.hits = 1; }], [0, function(l) { l.badge = false; }],
            [0, function(l) { l.log = {}; }], [0, function(l, g, i, p) { p.local = 5; }],
            [0, function(l, g, i, p) { p.local = undefined; }], [0, function(l) { l.glod = 1; }],
            [0, function(l) { delete l.gold; }],
            // A container's methods act at once, where a callback may write, and run no `valueOf`.
            [2, function(l) { l.log.set(0, 1); }], [0, function(l) { l.log.at({ valueOf: function() { return 1; } }); }],
            [0, function(l) { l.log.set(1, 3); if (l.log.last() !== 3 || l.log.at(1) !== 3) throw Error("read"); }],
            // More than the arena holds: the collector moves what the copier holds.
            [0, function(l) { var a = []; for (var k = 0; k < 400; ++k) { a = [k, "s" + k]; } l.gold = a[0] + 500; }],
            [0, function() { var x = { toString: function() { throw x; } }; throw x; }]
        ];
        // The same with an api: what it does, and the mode.
        var kept;
        var calls = [
            [0, function(o) {
                if (o.inputs.both.join() !== "3,4" || o.inputs.deep.one !== 5 || o.inputs.single.join() !== "6" ||
                    o.global || Object.keys(o).sort().join() !== "api,inputs,local") throw Error("argument");
                o.api.max.best(99.5); o.api.add.marks(2.9); }],
            [0, function(o) { o.api.max.best(-1); o.api.add.marks(1); kept = o.api.max.best; }],
            [0, function(o) { o.api.add.marks(NaN); }], [0, function(o) { o.api.add.best(1); }],
            [0, function(o) { o.api.max.best("7"); }], [0, function(o) { o.api.max.shut(7); }],
            [4, function(o) { o.api.max.best(7); }], [2, function(o) { o.api.max.best(7); }], [4, function() { kept(7); }],
            [0, function(o) { o.api.read.best(); }], [0, function(o) { o.api.time; }],
            [0, function(o) { o.api.timers.later.start(1); }], [0, function(o) { o.api.timers.sooner.cancel(); }],
            [0, function(o) { o.api.add.marks({ valueOf: function() { return 1; } }); }],
            // Reading what is not recorded elsewhere, as the root may.
            [8, function(o) { if (o.api.read.best() !== 40 || o.api.read.marks() !== 9) throw Error("read"); o.local.gold = 11; }]
        ];
        for (var c = 1; c <= cases.length + calls.length; ++c) {
            api.event(c, true, 0, 255, 0, 255, 0);
            if (c <= cases.length) continue;
            api.captureDefinition(c, 1, 0, 9, 2, 1);
            api.captureDefinition(c, 2, 0, 9, 1, 1);
            api.captureDefinition(c, 3, 0, 9, 1, 1);
        }
        api.install(function(event, phase) {
            if (phase === 0) return true;
            if (event <= cases.length) return run(cases[event - 1][0], cases[event - 1][1]);
            var call = calls[event - cases.length - 1], o = api.load(call[0], 1);
            call[1](o);
            api.store(o, call[0], 1);
            return true;
        }, table);
    })(__mjaculusModules["tet-bayou"]);
)";

/// What a render read besides the state renders again when it changes: a value of the game it heard, a neighbor's.
void heard_reads() {
    struct Heard final : bayou::Reads {
        std::int32_t shared_value = 3;
        std::uint64_t advertised = 7;

        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0;
        }

        std::uint64_t neighbor_value(bricks::tet::DeviceId, std::uint32_t, std::uint32_t) const override {
            return advertised;
        }

        std::optional<std::int32_t> shared(std::uint32_t) const override {
            return shared_value;
        }
    } heard;

    bricks::tet::partial::RenderReads reads;
    require(!reads.changed(heard)); // nothing read, nothing changed
    reads.begin(heard);
    require(reads.shared(0) == 3 && reads.neighbor_value(9, 1, 0) == 7);
    reads.end();
    require(!reads.changed(heard)); // the same values
    heard.shared_value = -1;
    require(reads.changed(heard)); // a value of the game it heard changed
    heard.shared_value = 3;
    heard.advertised = 8;
    require(reads.changed(heard)); // a neighbor's advertised value changed
    reads.begin(heard);
    reads.end();
    require(!reads.changed(heard)); // a render that read nothing waits for its state
}

/// `load` and `store` (docs/screens.md): what a callback reads, how each kind of
/// field is written back, and the writes each mode refuses.
/**
 * A render's calls out of range (docs/screens.md#what-a-device-can-do): a board ignores them, and the simulator's board
 * does too, keeping each once as a warning: a place off the board, a part of one, a colour past 0xffffff, a button or a
 * sound the board lacks. A rectangle is cut to the panel's edges, and only one with nothing left is ignored.
 */
void render_warnings() {
    const std::string logic = R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
            n.field([0, 0, 100, 0, 3, 0, 1, 0, 0, 1, 1, 0]);
            n.install(function(event, phase) { return true; });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.renderer(function(event, api) {
                var twelve = n.read(0) * 4;
                api.leds.set(twelve, 255); api.leds.set(twelve, 255); api.leds.set(2.5, 255); api.leds.set(3, 0x1000000);
                api.leds.fill(-1); api.leds.set(11, 255);
                api.display.set(9, twelve, 0); api.status.set(4, 0);
                api.panel.rect(-2, 0, 4, 4, 1); api.panel.rect(64, 0, 4, 4, 1); api.panel.rect(0, 0, 0, 4, 1);
                api.screen.button("middle", "Go"); api.screen.popupButton("back", "Close");
                api.playSound("boom"); api.playSound("beep");
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(versioned(logic), adapter);
    const auto state = game.initial();
    bricks::tet::test::GenericHardware board;
    game.bind([&board](bricks::tet::RenderApi& api) { board.bind(api); });
    game.render(state, {});

    const std::vector<std::string> warnings{
        "leds.set(12,255): off the board, which is 0 to 11",
        "leds.set(2.5,255): off the board, which is 0 to 11",
        "leds.set(3,16777216): not a colour, 0xrrggbb",
        "leds.fill(-1): not a colour, 0xrrggbb",
        "display.set(9,12,0): off the board, which is 0 to 9",
        "panel.rect(64,0,4,4,1): off the board, which is 0 to 63",
        "panel.rect(0,0,0,4,1): off the board, which is 0 to 63",
        "screen.button(middle): no such button",
        "playSound(boom): no such sound"};
    require(board._render_warnings == warnings);

    const std::vector<std::string> told{"leds.set(11,255)", "status.set(4,0)", "panel.rect(-2,0,4,4,1)",
                                        "screen.popupButton(back,Close,1)", "playSound(beep)"};
    require(board._told == told);

    // What a player near it sees: the lights set, the rest dark; the ignored calls changed none.
    require(board._lit.at("leds").size() == 12 && board._lit.at("leds")[11] == 255 &&
            std::count(board._lit.at("leds").begin(), board._lit.at("leds").end(), 0u) == 11);
    require(board._lit.at("status").size() == 5 && !board._lit.contains("display"));
}

/**
 * Arithmetic in rules (docs/rules.md#arithmetic), as the build emits it for test/fixtures/arithmetic: computed in a wide
 * signed number, then written by the field's own rules. In a rule a result past the bounds stops at them; where a write
 * is exact, as in a transaction's half, it fails the action.
 */
void arithmetic(const char* directory) {
    const auto package = bricks::tet::test::read_package(directory, "arithmetic");
    const auto index = bricks::tet::decode_package_index(package);
    const auto code = [&](PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto counter = bayou::load_class<Game>(index, code, *index.find_class("counter"), std::nullopt, Game::arena_bytes);
    // Events in name order; fields a (0..100, 10), b (0..100, 3), c (5..50, 20).
    enum : std::uint32_t { below = 1, huge, quotient, remainder, room, smaller, sum, takes, test, zero };
    enum : std::size_t { a, b, c };
    auto state = counter->initial();
    Heard heard;
    Emitted emitted;
    const auto run = [&](std::uint32_t event, bool exact = false) {
        return counter->execute(state, {.entry = Entry::Event, .code = event}, {.exact = exact}, heard, emitted);
    };
    const auto values = [&] {
        return std::array{counter->value(state, a), counter->value(state, b), counter->value(state, c)};
    };
    using Values = std::array<std::uint64_t, 3>;

    require(run(sum) == Outcome::Applied && values() == Values{13, 3, 20});
    // 3 - 13 is -10: adding it takes 10.
    require(run(takes) == Outcome::Applied && values() == Values{13, 3, 10});
    // -10 is below c's minimum: a rule's write stops at 5, an exact one fails and changes nothing.
    require(run(below, true) != Outcome::Applied && values() == Values{13, 3, 10});
    require(run(below) == Outcome::Applied && values() == Values{13, 3, 5});
    // A test of a negative number: a holds at least -47.
    require(run(test) == Outcome::Applied && values() == Values{13, 4, 5});
    // -13 / 4 truncates toward zero, to -3, which stops at a's minimum.
    require(run(quotient) == Outcome::Applied && values() == Values{0, 4, 5});
    // By 0, div and mod are 0.
    state = counter->initial();
    require(run(zero) == Outcome::Applied && values() == Values{0, 0, 20});
    // -7 mod 3 is -1, as in C: b is 4.
    require(run(remainder) == Outcome::Applied && values() == Values{0, 4, 20});
    // Past the wide number it saturates; a's write stops at its maximum.
    require(run(huge) == Outcome::Applied && values() == Values{100, 4, 20});
    require(run(huge, true) != Outcome::Applied && values() == Values{100, 4, 20});
    // least, most and clamp, each on the fields as they were before the event: c is a's 100 stopped at 49.
    require(run(smaller) == Outcome::Applied && values() == Values{4, 20, 49});
    // c.max is a number: c's room is 1, which stops at c's minimum, 5.
    require(run(room) == Outcome::Applied && values() == Values{4, 20, 5});
}

void callback_copies() {
    Game game(versioned(copier_logic), std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    std::uint32_t ran = 0;
    Bytes values;
    const auto run = [&] {
        return game.execute(state, {.entry = Entry::Event, .code = ++ran, .values = values}, {}, heard, emitted);
    };
    const auto applies = [&](std::uint32_t gold, std::uint32_t round, std::uint64_t friend_id, std::uint32_t hits,
                             bool badge) {
        return run() == Outcome::Applied && game.value(state, 0) == gold && game.value(state, 1) == round &&
               game.value(state, 2) == friend_id && game.value(state, 5) == hits && game.value(state, 6) == badge;
    };
    const auto stops = [&] {
        const auto before = state;
        return throws([&] { run(); }) && state == before;
    };

    require(applies(17, 4, 0xffffffffffff, 3, true) && game.value(state, 4) == 9);
    require(applies(5, 9, 0, 3, true));
    require(applies(1000, 9, 0, 3, true));
    // A guard writes nothing, a transaction's rule no global field, a full root's reaction no LVar.
    require(applies(1000, 9, 0, 3, true));
    require(stops());
    require(stops());
    require(applies(6, 9, 0, 4, true));
    require(stops());
    require(applies(6, 9, 0, 4, true));
    require(stops());
    // The flag is already raised, so that is no change.
    require(applies(6, 9, 0, 4, true));
    // Info, what is not a number.
    for (int i = 0; i < 4; ++i)
        require(stops());

    require(applies(6, 9, 0, 4, true) && game.value(state, 4) == 1);
    // Not a number, a smaller counter, a lowered Flag, a container, a whole part twice, a misspelled field, one deleted, a
    // container's write in a guard, and what is not a number to a method.
    for (int i = 0; i < 10; ++i)
        require(stops());
    require(applies(6, 9, 0, 4, true));
    require(applies(899, 9, 0, 4, true));
    // A thrown value whose text throws in its turn.
    require(stops());

    // The api's calls on the LVars all devices share: a Max in its range, and a counter.
    values = bytes({{3, 1}, {4, 1}, {5, 1}, {6, 1}});
    require(run() == Outcome::Applied && game.value(state, 7) == 50 && game.value(state, 8) == 2);
    require(run() == Outcome::Applied && game.value(state, 7) == 50 && game.value(state, 8) == 3);
    // Not a number, the wrong kind, no number, one not to be written, two modes that write none, the last again by
    // a function kept from before, a read where none is recorded, no recorded time twice, no such timer, an object to
    // convert.
    for (int i = 0; i < 12; ++i)
        require(stops());

    heard.lvars[{65544, 0}] = 40;
    heard.lvars[{65545, 0}] = 9;
    require(run() == Outcome::Applied && game.value(state, 0) == 11);
}

/// A callback's list container, whose object is made anew for each call, and an api call that fails.
void callback_lists() {
    Game game(versioned(R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
            n.field([0, 0, 99, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 9, 0, 4, 0, 2, 0, 0, 1, 1, 1]);
            n.field([2, 0, 4294967295, 0, 8, 0, 3, 0, 0, 1, 4, 2]);
            n.field([3, 4, 0, 14, 0, 6], 0);
            for (var i = 1; i <= 5; ++i) { n.event(i, true, 0, 255, 0, 255, 0); n.recordTime(i); }
            var callbacks = [
                function(o) {
                    var log = o.local.log;
                    log.calls = (log.calls || 0) + 1;
                    log.append(o.params.log + log.size());
                    o.local.gold = log.calls * 10 + log.size();
                },
                function(o) { o.local.gold = o.local.log.last(); o.local.log.pop(); },
                function(o) { o.local.log.clear(); o.local.gold = o.local.log.size(); },
                function(o) { o.local.log.append(1); return true; },
                function(o) { try { o.api.timers.ring.start(NaN); } catch (e) { o.local.gold = 77; } }
            ];
            function call(mode, i) {
                var o = n.load(mode, i), r = callbacks[i](o);
                n.store(o, mode, i);
                return r;
            }
            n.install(function(event, phase) {
                if (phase === 0) return event === 4 ? call(2, 3) : true;
                call(0, event - 1);
                return true;
            }, "m\tlocal\tgold\t0\tlog\t4\nm\tparams\tlog\t8\ne\tschedule\tring\t2\t0\n" +
               "c\tlocal,params\t-\nc\tlocal\t-\nc\tlocal\t-\nc\tlocal\t-\nc\tlocal\t0");
        })(__mjaculusModules["tet-bayou"]);
    )"), std::nullopt);
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    const auto time = bytes({{50, 4}});
    const auto gold = [&](std::uint32_t code) {
        require(game.execute(state, {.entry = Entry::Event, .code = code, .values = time}, {}, heard, emitted) ==
                Outcome::Applied);
        return game.value(state, 0);
    };

    require(gold(1) == 11 && gold(1) == 12 && gold(1) == 13);
    require(gold(2) == 6 && gold(2) == 5 && gold(1) == 12);
    require(gold(3) == 0 && gold(1) == 11);
    const auto before = state;
    require(throws([&] { gold(4); }) && state == before);
    require(gold(5) == 77 && game.value(state, 2) == 8);
}

/// A callback changes shared values through its api, and reads the one its event recorded.
void callback_shared() {
    Game game(versioned(R"(
        (function(n) {
            n.configure(false, 1, @FORMAT@);
            n.field([0, 0, 1000, 0, 0, 0, 1, 0, 0, 1, 2, 0]);
            n.field([5, 900, 0, 1000], 3);
            n.field([1, 0, 0, 9], 3);
            n.event(1, false, 0, 255, 0, 255, 0); n.observe(1, 1, 0, 1000, 8, 0, 0, 0); n.recordTime(1); n.tick(1, 1000, 1000);
            function callback(o) {
                o.local.gold = o.inputs.hp;
                o.api.subtract.hp(3);
                o.api.add.hp(2);
                o.api.max.top(4.9);
                if (o.api.read || o.api.set) throw new Error("none of these");
            }
            n.install(function(event, phase) {
                if (phase !== 0) { var o = n.load(0, 0); callback(o); n.store(o, 0, 0); }
                return true;
            }, "m\tlocal\tgold\t0\ne\tadd\thp\t0\t0\tsubtract\thp\t0\t0\tmax\ttop\t1\t0\n" +
               "c\tlocal,inputs\t0\tinputs.hp\t1\t1\t0");
        })(__mjaculusModules["tet-bayou"]);
    )"), std::nullopt);
    using bricks::tet::shared::Operation;
    auto state = game.initial();
    Heard heard;
    Emitted emitted;
    heard.hp = 640;
    std::array<std::uint8_t, Game::max_record_bytes> out{};
    const auto call = game.tick(1, state, 1000, heard, out);
    require(call.has_value());

    heard.hp.reset(); // As in replay: the value is the record's.
    require(game.execute(state, *call, {}, heard, emitted) == Outcome::Applied && game.value(state, 0) == 640);
    require(emitted.shares.size() == 3 && emitted.shares[0].amount == -3 && emitted.shares[1].amount == 2 &&
            emitted.shares[0].slot == 0 && emitted.shares[2].slot == 1 && emitted.shares[2].amount == 4 &&
            emitted.shares[0].operation == Operation::Add && emitted.shares[2].operation == Operation::Raise);
}

/**
 * Scheduled events 1 `shut` and 3 `ring`, due at 1000 and 2000 from the start: shut's guard wants field 3 set and ring
 * counts in field 4. Inputs 4 `open` sets field 3, 6 `break` schedules 5 `broken`, whose guard throws, at 4000, and
 * 7 `poll` and 9 `ask` schedule 2 `polled`, which reads physical state, and 8 `asked`, which sends a request, at 1500.
 * 10 to 12 spend 1, 2 and 8, and the inputs 13 `read` and 14 `send` do what 2 and 8 do.
 */
const std::string timer_logic = R"(
    (function(n) {
        n.configure(false, 1, @FORMAT@);
        n.field([0, 0, 4294967295, 0, 1000, 0, 65537, 0, 0, 1, 4, 0]);
        n.field([1, 0, 4294967295, 0, 0, 0, 65538, 0, 0, 1, 4, 4]);
        n.field([2, 0, 4294967295, 0, 2000, 0, 65539, 0, 0, 1, 4, 8]);
        n.field([3, 0, 1, 0, 0, 0, 65540, 0, 0, 1, 1, 12]);
        n.field([4, 0, 9, 0, 0, 0, 65541, 0, 0, 1, 1, 13]);
        n.field([5, 0, 4294967295, 0, 0, 0, 65542, 0, 0, 1, 4, 14]);
        n.field([6, 0, 4294967295, 0, 0, 0, 65543, 0, 0, 1, 4, 18]);
        n.physical(0, 0, 9);
        n.event(1, false, 0, 255, 0, 255, 0); n.recordTime(1); n.schedule(1, 0);
        n.event(2, false, 0, 255, 0, 255, 0); n.observe(2, 1, 0, 9, 7, 0, 0, 0); n.recordTime(2); n.schedule(2, 1);
        n.event(3, false, 0, 255, 0, 255, 0); n.recordTime(3); n.schedule(3, 2);
        n.event(4, false, 0, 255, 0, 255, 0);
        n.event(5, false, 0, 255, 0, 255, 0); n.recordTime(5); n.schedule(5, 5);
        n.event(6, false, 0, 255, 0, 255, 0);
        n.event(7, false, 0, 255, 0, 255, 0);
        n.event(8, false, 0, 255, 0, 255, 0); n.recordTime(8); n.schedule(8, 6);
        n.event(9, false, 0, 255, 0, 255, 0);
        n.event(10, false, 0, 255, 0, 255, 0); n.recordTime(10); n.schedule(10, 0, true);
        n.event(11, false, 0, 255, 0, 255, 0); n.recordTime(11); n.schedule(11, 1, true);
        n.event(12, false, 0, 255, 0, 255, 0); n.recordTime(12); n.schedule(12, 6, true);
        n.event(13, false, 0, 255, 0, 255, 0); n.observe(13, 1, 0, 9, 7, 0, 0, 0);
        n.event(14, false, 0, 255, 0, 255, 0);
        n.message(0, 1, 0, 1, 1);
        n.install(function(event, phase) {
            if (phase === 0) {
                if (event === 5) throw new Error("broken");
                return event !== 1 || n.read(3) === 1;
            }
            if (event === 1) n.set(0, 0);
            if (event === 3) { n.set(2, 0); n.add(4, 1); }
            if (event === 4) n.set(3, 1);
            if (event === 6) n.set(5, 4000);
            if (event === 7) n.set(1, 1500);
            if (event === 8) { n.set(6, 0); n.request(1, [1]); }
            if (event === 9) n.set(6, 1500);
            if (event === 10) n.set(0, 0);
            if (event === 11) n.set(1, 0);
            if (event === 12) n.set(6, 0);
            if (event === 14) n.request(1, [1]);
            return true;
        });
    })(__mjaculusModules["tet-bayou"]);
)";
const std::string timer_adapter = R"(
    (function(n) {
        var codes = { open: 4, break: 6, poll: 7, ask: 9, read: 13, send: 14 };
        n.adapter(function(event) { return [codes[event]]; });
    })(__mjaculusModules["tet-bayou"]);
)";

/**
 * A refused scheduled event is spent, so that each has one try, in order, also when several are due at once; one whose
 * logic throws still stops the game. `play` is a device's or the root's, opened in the first session, and `open` opens
 * it in a session.
 */
template <class Play>
void spent_timers(Game& game, Play& play, bricks::tet::DeviceJournal& journal,
                  const std::function<void(std::uint32_t session)>& open) {
    using Result = typename Play::Result;
    const auto at = [](std::uint64_t now) {
        return bayou::DeviceTime{.now = now, .game = static_cast<std::uint32_t>(now)};
    };
    const auto due = [&](std::uint64_t now) { return play.due(at(now)); };
    const auto value = [&](std::size_t field) { return game.value(play.state(), field); };

    require(due(999) == Result::Ignored && due(1000) == Result::Refused && value(0) == 0);

    // It does not run later, when its guard would hold.
    require(play.input("open", at(1010)) == Result::Applied && due(1010) == Result::Ignored);
    require(due(2000) == Result::Applied && value(4) == 1 && due(2000) == Result::Ignored);

    // What is recorded replays alike.
    const auto live = play.state();
    open(5);
    require(play.state() == live && due(2010) == Result::Ignored);

    // A device that was busy or off tries each once, the earliest first.
    require(journal.start_session(Bytes{2}));
    open(6);
    require(due(9000) == Result::Refused && value(0) == 0 && value(2) == 2000);
    require(due(9000) == Result::Applied && value(4) == 1 && due(9000) == Result::Ignored);

    // A guard that throws is a hard error, and spends nothing.
    require(play.input("break", at(9010)) == Result::Applied);
    bool stopped = false;

    try {
        due(9020);
    } catch (const bricks::tet::HardError& failure) {
        stopped = failure.code() == bricks::tet::Error::Logic;
    }

    require(stopped && value(5) == 4000);
}

void timers_spent() {
    namespace partial = bricks::tet::partial;
    const Alone alone;
    Game game(versioned(timer_logic), timer_adapter);
    using Result = partial::LocalPlay::Result;
    const auto at = [](std::uint32_t now) { return bayou::DeviceTime{.now = now, .game = now}; };

    { // A failed poll refuses an input, and spends a timer.
        Viewed device(game, alone);
        auto& play = device.play;
        require(play.input("poll", at(10)) == Result::Applied && play.input("open", at(20)) == Result::Applied);
        require(play.due(at(1000)) == Result::Applied && play.input("read", at(1500)) == Result::Refused);
        require(play.due(at(1500)) == Result::Refused && game.value(play.state(), 1) == 0);
        require(play.due(at(1600)) == Result::Ignored);

        // A root's view of the device replays it alike.
        partial::DeviceView view(game, 5, 2);
        device.admit(view);
        require(view.actual() == play.state());
    }

    { // So does an outbox without room for its request.
        Viewed device(game, alone);
        auto& play = device.play;
        require(play.input("ask", at(10)) == Result::Applied && play.input("open", at(20)) == Result::Applied);
        require(play.due(at(1000)) == Result::Applied);

        while (!device.outbox.full())
            require(device.outbox.push(1, Bytes{1}).has_value());

        require(play.input("send", at(1500)) == Result::Full && !play.full());
        require(play.due(at(1500)) == Result::Refused && game.value(play.state(), 6) == 0 && !play.full());

        bricks::tet::AckFrame ack{.session = 5};
        ack.add({.owner = 2, .sequence = 1});
        Bytes frame(bricks::tet::frame_bytes);
        frame.resize(*ack.write(frame));
        require(device.outbox.receive(frame) && !device.outbox.full());
        require(play.due(at(1600)) == Result::Ignored && play.input("send", at(1600)) == Result::Applied);
    }

    { // A full journal stops the device, with its timer as it was.
        Viewed device(game, alone);

        while (device.journal.append(Bytes(200, 'x')))
            continue;

        while (device.journal.append(Bytes{'x'}))
            continue;

        require(device.play.due(at(1000)) == Result::Full && device.play.full());
        require(device.play.due(at(1010)) == Result::Full && game.value(device.play.state(), 0) == 1000);
    }

    {
        Viewed device(game, alone);
        spent_timers(game, device.play, device.journal, [&](std::uint32_t session) { device.play.open(session, 2); });
    }

    {
        esp_partition_t flash(64 * 4096);
        bricks::tet::DeviceJournal journal(&flash);
        require(journal.start_session(Bytes{1}));
        partial::StateCarrier carrier([] { return std::uint64_t{3}; }, {}, {});
        bricks::tet::AckBatch acks;
        partial::RootPlay play(game, journal, carrier, acks);
        play.open(5, 1);
        spent_timers(game, play, journal, [&](std::uint32_t session) { play.open(session, 1); });
    }
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 3);
    const auto bytes = read_hex(argv[1]);
    require(bytes.size() > 100);

    bricks::tet::MemoryFileStore library_files(64 * 4096);
    bricks::tet::Library library(library_files);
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
    arms_past_a_container();
    shared_engine();
    devices_table_checked();
    containers();
    adapter_game();
    adapter_entries();
    global_device();
    random_draws();
    timers_spent();
    views();
    root_views();
    callbacks(argv[2]);
    arithmetic(argv[2]);
    render_warnings();
    heard_reads();
    callback_copies();
    callback_lists();
    callback_shared();
    std::cout << "partial-root runtime JsGame on the golden package passed\n";
}
