// Neighbor bindings, stale reads, and onEnter and onLeave in games with a partial root, on the charging example: the
// neighbor table's choice of the nearest, and a player's own play as chargers come and go
// (tet/docs/neighborhood-interactions.md).

#include "support/payloads.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/interactions.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Play = partial::LocalPlay;
using Distance = partial::Distance;

using bricks::tet::test::bytes;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

/// The charging example's codes: class indexes base 0, charger 1, player 2; a charger's `level`, `open` and `warden`; the
/// player's state words and events, in name order.
constexpr std::uint32_t level = 131073, open = 131074, warden = 131075, arrivals = 65537;
enum Word : std::size_t { Best, Charge, Docked, Drawn, Station, Undocked, Ward, Arrivals };
/// Each arm of the player's onEnter and onLeave is an event of its own: Arrive and Return are enter_charger's, Depart and
/// Away leave_charger's.
enum Event : std::uint32_t { Draw = 1, Arrive, Return, Home, Depart, Away, Survey, Watch };

/// Owners 3 to 5 play chargers, and those whose low 32 bits are so.
struct Setup final : partial::StateCarrier::Directory {
    bool has(std::uint64_t mac) const override {
        const auto low = static_cast<std::uint32_t>(mac);
        return low >= 3 && low <= 5;
    }

    std::optional<std::size_t> class_of(bricks::tet::DeviceId) const override {
        return 1;
    }
};

const std::array slots{partial::LvarTable::Slot{.code = arrivals, .key = 0, .kind = bayou::LvarKind::Counter}};

/// A charger's beacon: `level` and `open`, a u8 each, and `warden`, a device id.
const std::vector<partial::Neighborhood::Field> charger_beacon{
    {.code = level, .width = 1, .min = 0}, {.code = open, .width = 1, .min = 0}, {.code = warden, .width = 6, .min = 0}};

/// A player hears chargers, which leave after 4 s, as the example declares; touch from −31 dBm and near from −33 here.
partial::Neighborhood::Plan chargers() {
    return {.capacity = 3,
            .leave_ms = {0, 4000, 0},
            .fields = {{}, charger_beacon, {}},
            .thresholds = {.touch = -31, .near = -33}};
}

/// A charger's beacon bytes.
Bytes beacon(std::uint8_t its_level, std::uint8_t is_open, bricks::tet::DeviceId its_warden = 0) {
    Bytes out{its_level, is_open};

    for (std::size_t i = 0; i < bricks::tet::device_id_bytes; ++i)
        out.push_back(static_cast<std::uint8_t>(its_warden >> (8 * i)));

    return out;
}

/// One player: its class, carrier, outbox and play, over a device journal that outlives restarts.
struct Resident {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    partial::Outbox outbox;
    std::unique_ptr<Play> play;
    std::array<std::uint32_t, 6> sequences{}; ///< By charger owner: the sequence of its last frame.

    Resident(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_run(Bytes{1}), "a run starts");

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{3}; }, setup, slots,
                                                          partial::StateCarrier::Plan{.neighbors = chargers()});
        play = std::make_unique<Play>(*game, *journal, *carrier, outbox);
        play->open(5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 9});
    }

    /// A frame of charger `from` at signal strength `rssi`, naming its warden if it has one; `changed` gives it a new
    /// sequence, as a change of its state would, else it repeats its last one, as its periodic advertisement does.
    void hear(bricks::tet::DeviceId from, std::uint32_t is_open, std::uint32_t its_level, std::int8_t rssi, std::uint64_t now,
              bool changed = false, bricks::tet::DeviceId its_warden = 0) {
        auto& sequence = sequences.at(from % 6);
        sequence += changed || sequence == 0;
        partial::StateFrame frame{.run = 5, .owner = from, .sequence = sequence};
        frame.advertise(beacon(static_cast<std::uint8_t>(its_level), static_cast<std::uint8_t>(is_open), its_warden));

        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes, carrier->lvars().widths()));
        require(carrier->receive(from, bytes, now, rssi), "a state frame");
    }

    /// Looks for entering and leaving at `now`, with game time equal to the device clock.
    void meet(std::uint64_t now, bool resumed = false) {
        play->meet({.now = now, .game = static_cast<std::uint32_t>(now)}, resumed);
    }

    std::uint64_t operator[](Word word) const {
        return play->value(word);
    }

    /// The code and values of the newest `E` record.
    std::pair<std::uint32_t, std::vector<std::uint8_t>> last_event() const {
        std::pair<std::uint32_t, std::vector<std::uint8_t>> out;

        journal->records(
            [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                if (bytes[0] != partial::LocalRecords::event_kind)
                    return true;

                const auto event = partial::LocalRecords::event(bytes, *game);
                out = {event.code, {event.values.begin(), event.values.end()}};
                return false;
            },
            DeviceJournal::Order::NewestFirst);

        return out;
    }
};

/// The nearest present neighbor that matches: by distance, then the one bound last among equals, then the strongest
/// signal (an unmeasured one weakest), then the smallest owner id.
void nearest() {
    partial::Neighborhood table({.capacity = 8, .leave_ms = {0, 1000}, .fields = {{}, charger_beacon}, .thresholds = {-31, -33}});
    const auto values = beacon(0, 1);
    const auto closed = beacon(0, 0);
    const auto any = [](const partial::Neighborhood::Neighbor&) { return true; };
    const auto owner = [&](auto&& matches, std::uint32_t previous = 0, Distance range = Distance::Far,
                           std::uint64_t now = 10) {
        const auto* found = table.nearest(1, range, matches, previous, now);
        return found ? bricks::tet::DeviceId{found->owner} : 0u;
    };

    require(owner(any) == 0, "nobody heard");
    table.hear(3, 1, 1, values, std::int8_t{-33}, 0);
    table.hear(4, 1, 1, values, std::int8_t{-32}, 0);
    table.hear(8, 1, 1, values, std::int8_t{-32}, 0);
    require(table.find(3)->distance == Distance::Near && table.find(4)->distance == Distance::Near, "both near");
    require(owner(any) == 4, "the stronger of two near, and of equal strengths the smaller owner id");
    require(owner(any, 3) == 3, "the one bound last while it is among the nearest");
    table.hear(5, 1, 1, values, std::int8_t{-30}, 0);
    require(owner(any, 3) == 5, "a nearer one wins over the one bound last");
    require(owner(any, 0, Distance::Near) == 5 && owner(any, 0, Distance::Touch) == 5, "touch is within near");

    table.hear(6, 1, 1, values, std::nullopt, 0);
    table.hear(7, 1, 1, closed, std::int8_t{-50}, 0);
    const auto far = [](const partial::Neighborhood::Neighbor& n) { return n.owner == 6 || n.owner == 7; };
    require(table.find(6)->distance == Distance::Far && table.find(7)->distance == Distance::Far, "both far");
    require(owner(far) == 7, "an unmeasured neighbor is the weakest");
    require(owner(far, 0, Distance::Near) == 0, "neither is near");
    const auto opened = [&](const partial::Neighborhood::Neighbor& n) { return table.value(n, open) == 1u; };
    require(owner(opened, 0, Distance::Far) == 5 && owner(far) == 7, "where filters");
    require(owner(any, 0, Distance::Far, 1000) == 0, "nobody is present after the leave time");
    require(!table.nearest(2, Distance::Far, any, 0, 10), "another class");

    // An aggregate's age is its oldest contributor's; one that left counts no more.
    table.hear(3, 1, 1, values, std::int8_t{-33}, 400);
    const auto oldest = [&](std::uint64_t now) {
        return table.oldest([&](const partial::Neighborhood::Neighbor& n) { return table.present(n, now); });
    };
    require(oldest(500) == 0u && oldest(1200) == 400u && !oldest(1400), "the oldest present contributor");

    // Each entering is a new visit; hearing a present neighbor again is the same one.
    const auto visit = table.find(3)->visit;
    table.hear(3, 1, 2, values, std::int8_t{-33}, 800);
    require(table.find(3)->visit == visit, "still the same visit");
    table.hear(3, 1, 2, values, std::int8_t{-33}, 1800);
    require(table.find(3)->visit != visit, "a neighbor heard after leaving enters again");
}

/// A neighbor's whole 6-byte id, not its low 32 bits, reaches the event of its leaving.
void leaving_names_the_whole_id(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    constexpr bricks::tet::DeviceId wide = 0x0200'0000'0003;
    esp_partition_t flash(32 * 4096);
    Resident r(load, flash, true);

    r.hear(wide, 1, 10, -32, 1500);
    r.meet(1500);
    r.meet(6000);
    require(r[Undocked] == 1 && r.last_event() == std::pair{std::uint32_t{Depart}, bytes({{wide, 6}})},
            "onLeave has the neighbor's whole id");
}

/// A charger near and open enters the dock binding; it leaves when not heard for the leave time, when it closes or when
/// it moves off. Flapping within the leave time, and a restart within it, fire nothing.
void entering_and_leaving(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    Resident r(load, flash, true);

    r.hear(4, 1, 10, -36, 1000);
    r.meet(1000);
    require(r[Docked] == 0, "a far charger does not dock");

    r.hear(3, 1, 10, -32, 1500);
    r.meet(1500);
    require(r[Docked] == 1 && r[Station] == 3 && r[Arrivals] == 1, "a near open charger docks, once");
    require(r.last_event() == std::pair{std::uint32_t{Arrive}, bytes({{3, 6}})},
            "arrive is an E record with the charger's 6-byte id, two words");

    // Heard again, or silent within the leave time, and heard again: nothing.
    r.hear(3, 1, 10, -32, 3000);
    r.meet(3000);
    r.meet(6000);
    r.hear(3, 1, 10, -32, 6500);
    r.meet(7000);
    require(r[Docked] == 1 && r[Undocked] == 0 && r.play->sequence() == 2, "flapping within the leave time");

    // A charger that restarts beacons where it left off, with the same sequence: nothing either.
    r.hear(3, 1, 10, -32, 9000);
    r.meet(9000);
    require(r[Docked] == 1 && r[Undocked] == 0, "a restart within the leave time");

    // Not heard for the leave time: it left.
    r.meet(12'999);
    require(r[Undocked] == 0, "present until the leave time passes");
    r.meet(13'000);
    require(r[Undocked] == 1 && r.last_event() == std::pair{std::uint32_t{Depart}, bytes({{3, 6}})},
            "left when not heard for 4 s");

    // Back again, then closed: it leaves the binding, and enters it again when it opens.
    r.hear(3, 1, 10, -32, 14'000);
    r.meet(14'000);
    r.hear(3, 0, 10, -32, 14'500, true);
    r.meet(14'500);
    require(r[Docked] == 2 && r[Undocked] == 2, "closing leaves the binding");
    r.hear(3, 1, 10, -32, 15'000, true);
    r.meet(15'000);
    require(r[Docked] == 3 && r[Arrivals] == 3, "opening enters it again");

    // A fourth arrival takes the second arm, which counts nothing on the base; the third departure the second too.
    r.hear(3, 0, 10, -32, 15'100, true);
    r.meet(15'100);
    require(r[Undocked] == 3 && r.last_event().first == Away, "a departure after the second takes the second arm");
    r.hear(3, 1, 10, -32, 15'200, true);
    r.meet(15'200);
    require(r[Docked] == 4 && r[Arrivals] == 3 && r.last_event().first == Return,
            "an arrival after the third takes the second arm");

    // Moving off: the smoothed strength crosses near's threshold and its hysteresis after a few frames.
    for (std::uint64_t at = 15'500; at <= 17'000; at += 500) {
        r.hear(3, 1, 10, -40, at);
        r.meet(at);
    }

    require(r[Undocked] == 4 && r[Docked] == 4, "out of range is leaving");

    // Paused: nothing happens; a charger that came and went meanwhile fires nothing at resume, one still there enters.
    r.hear(4, 1, 10, -32, 18'000);
    r.hear(5, 1, 10, -32, 18'000);
    r.hear(5, 1, 10, -32, 21'000);
    r.meet(23'000, true);
    require(r[Docked] == 5 && r[Station] == 5, "only the charger still there at resume enters");

    // A charger in the binding that left and came back during a pause is still the same visit at resume.
    r.meet(24'000);
    r.hear(5, 1, 10, -32, 26'000);
    r.meet(29'000, true);
    require(r[Docked] == 5 && r[Undocked] == 4, "no leave and enter for one there before and after a pause");
    r.meet(31'000);
    require(r[Undocked] == 5, "and it leaves like any other");

    // Replay never consults the neighbor table: a restarted player, whose table is empty, comes back the same.
    const auto before = r.play->state();
    Resident again(load, flash, false);
    require(again.play->state() == before && again.carrier->neighborhood().size() == 0,
            "the same state from the journal");
    again.meet(31'000);
    require(again.play->state() == before, "and an empty table makes nothing leave");
}

/// A button event binds the nearest open charger and records its owner id, its level and when it was heard; the age
/// guard reads only recorded words.
void bindings(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    Resident r(load, flash, true);
    using R = Play::Result;

    require(r.play->input("draw", {.now = 1000, .game = 1000}) == R::Refused, "nobody to draw from");
    require(r.play->input("survey", {.now = 1000, .game = 1000}) == R::Refused, "nothing to survey");

    r.hear(3, 1, 10, -32, 1000);
    r.hear(4, 1, 20, -30, 1500);
    r.hear(5, 0, 90, -30, 1500);
    require(r.play->input("draw", {.now = 2000, .game = 2000}) == R::Applied && r[Charge] == 20, "the nearest open");
    require(r.last_event() == std::pair{std::uint32_t{Draw}, bytes({{4, 6}, {20, 1}, {1500}, {2000}})},
            "the id (six bytes), level, heard time and game time are recorded");

    // The table's time in game time, with the device's own conversion.
    r.play->interactions().game_time = [](std::uint64_t local_ms) { return static_cast<std::uint32_t>(local_ms / 2); };
    require(r.play->input("survey", {.now = 2000, .game = 2000}) == R::Applied && r[Best] == 90, "max over all");
    require(r.last_event().second == bytes({{90, 1}, {500}, {2000}}),
            "a max's heard time is its oldest contributor's, in the device's game time");

    // An aggregate covers the neighbors in its range that pass its tests: 3 is near, 4 at touch, and 5 at touch but
    // closed.
    const partial::Interactions::Live live(r.play->interactions(), {.now = 2000, .game = 2000});
    using enum bayou::Observation;
    const std::array is_open{bayou::NeighborCondition{.code = open, .min = 1, .max = 1}};
    const bayou::NeighborQuery touch{.class_index = 1, .range = 0}, near{.class_index = 1, .range = 1},
        open_touch{.class_index = 1, .range = 0, .where = is_open}, players{.class_index = 2};
    require(live.neighborhood(NeighborhoodCount, 1, near) == 3 && live.neighborhood(NeighborhoodCount, 1, touch) == 2 &&
                live.neighborhood(NeighborhoodCount, 1, open_touch) == 1 &&
                live.neighborhood(NeighborhoodCount, 2, players) == 0,
            "a count");
    require(live.neighborhood(NeighborhoodSum, level, near) == 120 && live.neighborhood(NeighborhoodSum, level, touch) == 110 &&
                live.neighborhood(NeighborhoodMax, level, open_touch) == 20,
            "a sum and a max");
    require(live.heard(NeighborhoodMax, level, near) == 500u && live.heard(NeighborhoodMax, level, touch) == 750u,
            "its age is of the neighbors it covers");
    r.play->interactions().game_time = nullptr;

    // Chargers 4 and 5 left; 3, heard again, is the one there.
    r.hear(3, 1, 10, -32, 5000);
    require(r.play->input("draw", {.now = 6000, .game = 6000}) == R::Applied && r[Charge] == 30, "the one left");
    require(r.last_event().second == bytes({{3, 6}, {10, 1}, {5000}, {6000}}), "bound to charger 3");

    // Replayed, the age guard is the record's: heard 10 s before the event or less.
    struct None final : bayou::Effects {
        void request(std::uint32_t, std::span<const std::uint8_t>) override {}
        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}
        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    } none;
    struct Nothing final : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0;
        }
        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0;
        }
    } nothing;
    const auto run = [&](std::uint64_t id, std::uint32_t level, std::uint32_t heard) {
        auto state = r.play->state();
        const auto values = bytes({{id, 6}, {level, 1}, {heard}, {20'000}});
        return r.game->execute(state, {.code = Draw, .values = values}, {}, nothing, none);
    };
    using O = bayou::SessionGame::Outcome;
    require(run(4, 20, 10'000) == O::Applied, "heard 10 s before");
    require(run(4, 20, 9999) == O::Refused, "heard longer ago");
    require(run(0, 0, 20'000) == O::Refused, "absent: no draw");
    require(run(std::uint64_t{1} << 32, 20, 10'000) == O::Applied, "an id whose low 32 bits are 0 is bound");
}

/**
 * A device id field on a device (tet/docs/state-layout.md#packing): `arrive` sets
 * `station` from the dock binding's id, six bytes at its offset; `home` compares it with the draw binding's; and the
 * player's state, a u8, u16s, a u32, the id and its counter component, comes back the same from a `P` snapshot and from
 * the records after it.
 */
void device_ids(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    using R = Play::Result;
    std::optional<Resident> r(std::in_place, load, flash, true);
    r->play->snapshot_every = 1;

    r->hear(3, 1, 10, -32, 1000);
    r->meet(1000);
    require((*r)[Docked] == 1 && (*r)[Station] == 3, "docked at charger 3");

    // best u8, charge, docked u16s, drawn u32, station id, undocked u16, ward id, then arrivals' u32 component.
    const auto& game = *r->game;
    const auto at = game.placement(Station);
    const auto& state = r->play->state();
    require(game.placement(Drawn).offset == 5 && game.placement(Drawn).width == 4 && at.offset == 9 && at.width == 6 &&
                game.placement(Ward).offset == 17 && game.placement(Ward).width == 6 && game.state_bytes() == 27,
            "the build's layout");
    require(state[9] == 3 && std::all_of(state.begin() + 10, state.begin() + 15, [](std::uint8_t b) { return b == 0; }),
            "the id's six bytes, little endian");

    // Charger 3 closes, so the dock leaves it and the draw binding finds charger 4, far but open: not home.
    r->hear(4, 1, 20, -36, 1200);
    r->hear(3, 0, 10, -32, 1500, true);
    r->meet(1500);
    require((*r)[Undocked] == 1 && (*r)[Station] == 3, "leaving keeps the station");
    require(r->play->input("home", {.now = 2000, .game = 2000}) == R::Refused, "charger 4 is not home");
    require(r->play->input("draw", {.now = 2000, .game = 2000}) == R::Applied && (*r)[Charge] == 20 &&
                (*r)[Drawn] == 20,
            "any open charger draws");

    // 3 opens again: docked there once more, and nearest, so home draws from it.
    r->hear(3, 1, 10, -32, 2500, true);
    r->meet(2500);
    require(r->play->input("home", {.now = 3000, .game = 3000}) == R::Applied && (*r)[Charge] == 30 &&
                (*r)[Drawn] == 30 && (*r)[Docked] == 2,
            "home draws from the charger docked at");

    // A P follows every record here: a restart replays none of them.
    const auto before = r->play->state();
    r.reset();
    r.emplace(load, flash, false);
    require(r->play->state() == before && r->play->replayed() == 0 && (*r)[Station] == 3,
            "the same state from the newest P");

    // Without snapshots, the records after the P replay onto it.
    r->hear(3, 1, 10, -32, 4000);
    r->meet(4000);
    require(r->play->input("home", {.now = 4500, .game = 4500}) == R::Applied && (*r)[Charge] == 40,
            "home after the restart");
    const auto after = r->play->state();
    r.reset();
    r.emplace(load, flash, false);
    require(r->play->state() == after && r->play->replayed() > 0 && (*r)[Drawn] == 40, "the same state replayed");

    // Charger 3 advertises a warden, a 6-byte id past 32 bits; watching copies it into the player's ward, and the E
    // record keeps it in six bytes, so replay restores it.
    constexpr bricks::tet::DeviceId keeper = 0xa1b2'c3d4'e5f6;
    r->hear(3, 1, 10, -32, 5000, true, keeper);
    require(r->play->input("watch", {.now = 5000, .game = 5000}) == R::Applied && (*r)[Ward] == keeper,
            "the bound neighbor's device id field, whole");
    const auto [code, words] = r->last_event();
    require(code == Watch && words == bytes({{3, 6}, {keeper, 6}}), "recorded after the binding's id in six bytes");
    const auto watched = r->play->state();
    r.reset();
    r.emplace(load, flash, false);
    require(r->play->state() == watched && (*r)[Ward] == keeper, "the id replayed from its record");
}

} // namespace

/**
 * Two chargers meet: of two devices of one class only the lower id runs the encounter,
 * so charger 3's `greet` binds charger 4 and charger 4's never binds 3: the meeting counts once. A tick's
 * binding of its own class follows the same rule; a
 * plain event's binds either.
 */
void lower_id_owns(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    const auto entered = [&](bricks::tet::DeviceId self, bricks::tet::DeviceId other) {
        const auto game = load();
        Setup setup;
        partial::StateCarrier carrier([] { return std::uint64_t{3}; }, setup, {},
                                      partial::StateCarrier::Plan{.neighbors = chargers()});
        carrier.open(5, self);
        partial::Interactions interactions(*game, carrier);
        partial::StateFrame frame{.run = 5, .owner = other, .sequence = 1};
        frame.advertise(beacon(10, 1));
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes, carrier.lvars().widths()));
        require(carrier.receive(other, bytes, 1000, -32), "a state frame");
        partial::Interactions::Live live(interactions, {.now = 1000});
        const bayou::NeighborQuery query{.class_index = game->class_id() - 1};
        const auto plain = live.neighbor(query);
        live.ticking = true;
        require(plain == other, "a plain event binds either");
        return std::pair(interactions.meet(1000, false).size(), live.neighbor(query));
    };

    require(entered(3, 4) == std::pair<std::size_t, bricks::tet::DeviceId>(1, 4), "the lower id greets and ticks with it");
    require(entered(4, 3) == std::pair<std::size_t, bricks::tet::DeviceId>(0, 0), "the higher id does neither");
}

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_neighbor_tests <charging/package.bin>");
    nearest();

    std::ifstream input(argv[1], std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(input), {}};
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("player");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    entering_and_leaving(load);
    leaving_names_the_whole_id(load);
    bindings(load);
    device_ids(load);
    lower_id_owns([&] {
        const auto class_index = *index.find_class("charger");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    });
    std::cout << "neighbor bindings, stale reads, entering and leaving passed\n";
}
