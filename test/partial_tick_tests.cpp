// Ticks, physical state, the version counters and tick merging in games with a partial root, on the partial-packs
// example: a pack's ticks at exact periods of game time, its poll function polled only after the hardware's update,
// clamped values, replay that never polls (tet/docs/neighborhood-interactions.md#ticks and #physical-state), and merged
// runs of firings journaled as `C` records (#tick-merging).

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <source_location>
#include <string>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Play = partial::LocalPlay;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

/// The partial-packs example's codes: class indexes base 0, charger 1, ghost 2, pack 3; a charger's `open`, the base's
/// `shots`; the pack's state words and events, in name order, its ticks last in the order declared; its `storm` timeline event.
constexpr std::uint32_t open = 131073, shots = 65537;
constexpr std::uint8_t storm = 3; ///< After the two of the runtime params.
enum Word : std::size_t { Beam, Busted, Cell, Charge, Points, Shielded, Shots, Trapped };
enum Event : std::uint32_t { Alarm = 1, Buy, Check, Drain, Fire, Idle, Recharge };

/// Owners 3 to 5 play chargers.
struct Setup final : partial::StateCarrier::Directory {
    bool has(std::uint64_t mac) const override {
        return mac >= 3 && mac <= 5;
    }

    std::optional<std::size_t> class_of(bricks::tet::DeviceId) const override {
        return 1;
    }
};

/// The pack's hardware: readings a test sets, and `update()` calls it counts.
struct Sensors final : tet::Sensors {
    std::map<std::string, std::int32_t, std::less<>> _readings{{"button", 0}, {"battery", 50}};
    std::uint32_t _version = 0;

    /// A reading changes; the hardware says so unless `quiet`.
    void set(const std::string& name, std::int32_t value, bool quiet = false) {
        _readings[name] = value;
        _version += !quiet;
    }

    std::uint32_t version() const override {
        return _version;
    }

    std::optional<std::int32_t> reading(std::string_view name) const override {
        const auto found = _readings.find(name);
        return found == _readings.end() ? std::nullopt : std::optional(found->second);
    }
};

const std::array slots{partial::LvarTable::Slot{.code = shots, .key = 0, .kind = bayou::LvarKind::Counter}};

/// One pack: its class, carrier, outbox and play, over a device journal that outlives restarts.
struct Resident {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    partial::Outbox outbox;
    std::unique_ptr<Play> play;

    /// Boots the pack; `sensors` null boots it without hardware, so any poll would fail. Its ticks merge if `merging`.
    Resident(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh,
             const tet::Sensors* sensors, bool merging = false) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_run(Bytes{1}), "a run starts");

        // A charger's beacon is its `open`, here a u32.
        const partial::Neighborhood::Plan chargers{.capacity = 3,
                                                   .leave_ms = {0, 4000, 0},
                                                   .fields = {{}, {{.code = open, .width = 4, .min = 0}}, {}},
                                                   .thresholds = {.touch = -31, .near = -33}};
        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{3}; }, setup, slots,
                                                          partial::StateCarrier::Plan{.neighbors = chargers});
        play = std::make_unique<Play>(*game, *journal, *carrier, outbox);
        play->interactions().sensors = sensors;
        play->merging = merging;
        play->open(5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 9});
    }

    /// Ticks at `game`, with the device clock 7 ms ahead of game time.
    std::size_t tick(std::uint64_t game) {
        return play->tick({.now = game + 7, .game = static_cast<std::uint32_t>(game)});
    }

    std::uint32_t operator[](Word word) const {
        return play->value(word);
    }

    /// The code and values of every `E` record, oldest first.
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> events() const {
        std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] == partial::LocalRecords::event_kind) {
                const auto event = partial::LocalRecords::event(bytes, *game);
                out.emplace_back(event.code, std::vector<std::uint8_t>(event.values.begin(), event.values.end()));
            }

            return true;
        });

        return out;
    }

    /// Every game record's kind, oldest first.
    std::string kinds() const {
        std::string out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            out.push_back(static_cast<char>(bytes[0]));
            return true;
        });

        return out;
    }

    /// A `C` record: its periods and one period's tick codes.
    struct Run {
        std::uint32_t count = 0;
        std::vector<std::uint32_t> codes{};
    };

    /// The `C` records, oldest first.
    std::vector<Run> runs() const {
        std::vector<Run> out;
        std::array<partial::LocalRecords::Firing, 8> firings{};

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] != partial::LocalRecords::run_kind)
                return true;

            const auto run = partial::LocalRecords::run(bytes, *game, firings);
            auto& added = out.emplace_back(Run{.count = run.count});

            for (const auto& firing : run.firings)
                added.codes.push_back(firing.code);

            return true;
        });

        return out;
    }

    /// The values of the newest `L` record.
    std::vector<std::uint8_t> last_timeline_event() const {
        std::vector<std::uint8_t> out;

        journal->records(
            [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                if (bytes[0] != partial::LocalRecords::timeline_event_kind)
                    return true;

                const auto timeline_event = partial::LocalRecords::timeline_event(bytes, *game);
                out.assign(timeline_event.data.begin(), timeline_event.data.end());
                return false;
            },
            DeviceJournal::Order::NewestFirst);

        return out;
    }

    /// The full root's view of the pack from its records, as a root replays them, and the next number.
    std::pair<Play::State, std::uint32_t> actual() const {
        partial::DeviceView view(*game, 5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 9});

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            view.admit(bytes);
            return true;
        });

        return {view.actual(), view.sequence()};
    }

    /// A frame of open charger `from` at signal strength `rssi`.
    void hear(std::uint32_t from, std::int8_t rssi, std::uint64_t now, std::uint32_t sequence = 1,
              std::uint8_t is_open = 1) {
        partial::StateFrame frame{.run = 5, .owner = from, .sequence = sequence};
        frame.advertise(Bytes{is_open, 0, 0, 0});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes, carrier->lvars().widths()));
        require(carrier->receive(from, bytes, now, rssi), "a state frame");
    }
};

/// The drain tick fires once per period at exactly its game time, however unevenly the run asks; a gap fires once,
/// at the latest period, without catching up; a boot starts with the first period after its game time.
void periods(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    Sensors sensors;
    std::size_t drained = 0;

    {
        Resident r(load, flash, true, &sensors);
        require(r[Charge] == 60, "a pack starts with 60 charge");
        require(r.tick(250) == 0 && r.play->next_tick(Drain) == 1000, "the first period is the first after the start");

        // 30 s asked every 337 ms: one drain at the first ask in each period, and the next period always a whole
        // second on from the last, so asking late never shifts the schedule.
        std::uint64_t period = 1000;
        for (std::uint64_t at = 587; at <= 30'250; at += 337) {
            const auto fired = r.tick(at);
            require(fired == (at >= period ? 2u : 0u), "a drain and an idle exactly when their period has come");

            if (fired)
                period += 1000;

            require(r.play->next_tick(Drain) == period, "the next period is the next whole second");
        }

        require(r[Charge] == 30, "one drain per second");

        for (const auto& event : r.events())
            drained += event.first == Drain;

        require(drained == 30, "thirty drains journaled");

        // Busy from 30.25 s to 35.5 s: one drain, at 35 s, then on at 36 s.
        require(r.tick(35'500) == 2 && r[Charge] == 29, "a gap fires once");
        require(r.play->next_tick(Drain) == 36'000, "at the latest period, and goes on from it");
        require(r.tick(35'999) == 0 && r.tick(36'000) == 2 && r[Charge] == 28, "exactly at the period");
    }

    // A boot at 40.5 s replays without making up the periods missed while off.
    Resident again(load, flash, false, &sensors);
    require(again[Charge] == 28 && again.play->replayed() == 2 * (drained + 2), "replay restores the drains and idles");
    require(again.tick(40'500) == 0 && again.play->next_tick(Drain) == 41'000, "no catch-up after a boot");
    require(again.tick(41'000) == 2 && again[Charge] == 27, "the next period fires");

    // A false guard is not journaled and retries at the next period: an empty pack does not drain.
    const auto journaled = again.events().size();
    for (std::uint64_t at = 42'000; at <= 80'000; at += 1000)
        again.tick(at);

    require(again[Charge] == 0, "drained to empty");
    require(again.events().size() == journaled + 27 + 39, "no drain record for a false guard; idle every second");
}

/// The poll function runs only when an event reads physical state and the hardware updated since the last poll;
/// what it read is recorded, clamped to the field's range, and replay never polls.
void polling(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    Sensors sensors;
    sensors._readings["battery"] = 150;

    {
        Resident r(load, flash, true, &sensors);
        require(r.tick(0) == 0 && r.play->interactions()._polls == 0, "nothing polled at open");

        // `check` reads the battery: one poll, clamped to 100 and recorded.
        require(r.play->input("check", {.now = 100, .game = 100}) == Play::Result::Applied, "check applies");
        require(r[Cell] == 100 && r.play->interactions()._polls == 1, "clamped to the field's maximum");
        require(r.events().back().second.front() == 100, "the clamped value is recorded");

        // The fire and idle ticks read the trigger each second; nothing updated, so nothing is polled again.
        for (std::uint64_t at = 1000; at <= 3000; at += 1000)
            r.tick(at);

        require(r.play->interactions()._polls == 1, "no poll without an update");
        require(r[Shots] == 0 && r[Charge] == 57, "only drains while the trigger is up");

        // A press the hardware does not report through update() is not seen.
        sensors.set("button", 1, true);
        r.tick(4000);
        require(r.play->interactions()._polls == 1 && r[Shots] == 0, "a quiet change is not polled");

        // Updated: the next firing polls, and the pack fires.
        sensors.set("button", 1);
        require(r.tick(5000) == 2 && r.play->interactions()._polls == 2, "one poll for both ticks of the period");
        require(r[Shots] == 1 && r[Beam] == 1 && r[Charge] == 56 - 1 - 5, "fire at 5 s");
        r.tick(6000);
        require(r.play->interactions()._polls == 2 && r[Shots] == 2, "held: fires again without polling");

        // Released, below the range: the battery clamps to 0.
        sensors.set("button", 0);
        sensors.set("battery", -5);
        r.tick(7000);
        require(r[Beam] == 0 && r[Shots] == 2, "idle when released");
        require(r.play->input("check", {.now = 7100, .game = 7100}) == Play::Result::Applied, "check");
        require(r[Cell] == 0 && r.play->interactions()._polls == 3,
                "clamped to the field's minimum, polled once since the update");

        // The storm warning: its reaction reads the battery, recorded after the timeline event's data.
        sensors.set("battery", 30);
        const std::array<std::uint8_t, 1> level{4};
        require(r.play->timeline_event(1, storm, level, {.now = 7500, .game = 7500}) == Play::Result::Applied,
                "a timeline event");
        require(r[Shielded] == 1 && r.play->interactions()._polls == 4, "shielded at 30 %");
        require((r.last_timeline_event() == std::vector<std::uint8_t>{4, 30}),
                "the L record holds data, then the battery");
    }

    // Replay with no hardware at all: polling would fail, so the state shows that nothing polled.
    Resident again(load, flash, false, nullptr);
    require(again.play->interactions()._polls == 0, "replay never polls");
    require(again[Cell] == 0 && again[Shots] == 2 && again[Shielded] == 1, "replay uses the recorded values");
}

/// A recharge tick binds the nearest open charger at each firing.
void bindings(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    Sensors sensors;
    Resident r(load, flash, true, &sensors);
    r.tick(0);

    // A charger far away does not recharge: the binding wants one near.
    r.hear(4, -60, 600);
    r.tick(1000);
    require(r[Charge] == 59, "drain alone");

    // One near: 10 more each second, recorded as the bound charger's owner.
    r.hear(3, -32, 1500);
    r.tick(2000);
    require(r[Charge] == 59 - 1 + 10, "recharged");
    const auto events = r.events();
    const auto recharge = events.back();
    require(recharge.first == Recharge && recharge.second.front() == 3, "bound to charger 3");

    // A survey takes two open chargers near: the one far away does not count, nor does a closed one.
    const auto survey = [&] { return r.play->input("survey", {.now = 2100, .game = 2100}); };
    require(survey() == Play::Result::Refused, "one near, one far");
    for (int i = 0; i < 20; ++i) // its signal is smoothed
        r.hear(4, -20, 2050, 2, 0);

    require(survey() == Play::Result::Refused, "the second near, but closed");
    r.hear(4, -20, 2060, 3);
    require(survey() == Play::Result::Applied && r[Points] == 31, "two open chargers near");

    // Neither is heard for the leave time, and the recharge stops.
    r.hear(3, -32, 2500);
    r.tick(7000);
    require(r[Charge] == 68 - 1, "drain alone once it left");
}

/// A released pack drains and idles each second: the periods merge in RAM into one run, journaled as one `C` record
/// when it closes, at its 10 s bound, before any other record and at a pause. Firings with an outward
/// effect, or that change an advertised value, are journaled alone, and a firing that stops applying closes the run.
void merging(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    Sensors sensors;
    Resident r(load, flash, true, &sensors, true);
    r.tick(0);

    for (std::uint64_t at = 1000; at <= 9000; at += 1000)
        require(r.tick(at) == 2, "a drain and an idle each second");

    require(r.kinds().empty() && r.play->merged() == 18 && r[Charge] == 51, "nine periods applied in RAM, none journaled");

    // The 10 s bound: the tenth period closes the run as one record, the eleventh opens another.
    require(r.tick(10'000) == 2 && r.kinds() == "C" && r.play->merged() == 0 && r[Charge] == 50, "closed at its bound");
    require(r.play->sequence() == 21, "each merged firing took its event sequence");
    require(r.tick(11'000) == 2 && r.kinds() == "C" && r.play->merged() == 2, "and another opens");
    const auto first = r.runs().front();
    require(first.count == 10 && (first.codes == std::vector<std::uint32_t>{Drain, Idle}), "ten periods of two ticks");

    // Any other record closes the run first: the check's E follows the run's C, and a timeline event's L likewise.
    r.tick(12'000);
    r.tick(13'000);
    require(r.play->input("check", {.now = 13'507, .game = 13'500}) == Play::Result::Applied, "check applies");
    require(r.kinds() == "CCE" && r.runs().back().count == 3, "the run, then the check");
    r.tick(14'000);
    r.tick(15'000);
    const std::array<std::uint8_t, 1> level{1};
    require(r.play->timeline_event(1, storm, level, {.now = 15'507, .game = 15'500}) == Play::Result::Applied,
            "a timeline event");
    require(r.kinds() == "CCECL", "the run, then the timeline event");

    // A pause closes the run; a run of one period is journaled as its E records.
    r.tick(16'000);
    r.tick(17'000);
    r.play->control();
    require(r.kinds() == "CCECLC", "a pause closes the run");
    r.tick(18'000);
    r.play->control();
    require(r.kinds() == "CCECLCEE", "one period: two E records");
    r.tick(19'000);
    r.tick(20'000);
    r.play->control();
    require(r.kinds() == "CCECLCEEC" && r.play->merged() == 0, "and again");

    // The trigger held: fire adds to the base's shots, an outward effect, so its period is journaled as events. The
    // first idle after the release turns the advertised beam off: alone too. The next period merges again.
    sensors.set("button", 1);
    r.tick(21'000);
    require(r.kinds() == "CCECLCEECEE" && r[Beam] == 1 && r[Shots] == 1, "drain and fire as events");
    sensors.set("button", 0);
    r.tick(22'000);
    require(r.kinds() == "CCECLCEECEEEE" && r[Beam] == 0, "the beam turned off as events");
    r.tick(23'000);
    require(r.kinds() == "CCECLCEECEEEE" && r.play->merged() == 2, "unchanged since: merged");

    // A firing that stops applying closes the run: once the charge is gone the drain's guard fails, the period's
    // firings differ, and the idle alone opens a new run.
    const auto charge = r[Charge];
    std::uint64_t at = 23'000;

    while (r[Charge] > 0)
        r.tick(at += 1000);

    require(at == 23'000 + 1000 * std::uint64_t{charge} && r.play->merged() != 0, "drained to empty in runs");
    const auto closed = r.runs().size();
    r.tick(at += 1000);
    require(r.runs().size() == closed + 1 && r.runs().back().codes == std::vector<std::uint32_t>{Drain, Idle},
            "the drain's last run closed");
    require(r.play->merged() == 1, "the idle alone opens a new run");

    // A period in which no tick applies closes the run too, as nothing can extend it: no later firing has to come.
    sensors.set("button", 1);
    const auto before = r.kinds().size();
    require(r.tick(at += 1000) == 0 && r.play->merged() == 0 && r.kinds().size() == before + 1, "ticks that stop close it");
    r.tick(at += 1000);
    require(r.kinds().size() == before + 1, "once");
}

/// A power cut loses the firings since the last `C`: the device comes back as if it had been off for them, its
/// state and sequence those of the last `C`, which replays as its firings.
void power_cut(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    Sensors sensors;

    {
        Resident r(load, flash, true, &sensors, true);
        r.tick(0);

        for (std::uint64_t at = 1000; at <= 13'000; at += 1000)
            r.tick(at);

        require(r[Charge] == 47 && r.play->merged() == 6 && r.runs().size() == 1, "three periods since the C");
    }

    Resident again(load, flash, false, &sensors, true);
    require(again[Charge] == 50 && again.play->sequence() == 21, "as of the C: ten drains, sequences 1 to 20");
    require(again.play->replayed() == 20, "replayed as its firings");
    require(again.tick(13'500) == 0 && again.tick(14'000) == 2 && again.play->sequence() == 23,
            "no catch-up; the lost sequences are handed out again");
}

/// The same random play with and without merging: the states agree at every step, a boot replays the same state from
/// either journal, as does a full root's actual view (`DeviceView`), and the merged journal holds fewer records.
/// Presses and releases, a charger coming and going, checks, timeline events and pauses close and open runs, mixed ones
/// (drain, idle, recharge) included.
void same_as_unmerged(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    std::size_t merged_records = 0, plain_records = 0;

    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
        esp_partition_t a(64 * 4096), b(64 * 4096);
        Sensors one, two;
        std::mt19937 random(seed);
        Play::State live{};

        {
            Resident merged(load, a, true, &one, true), plain(load, b, true, &two, false);
            std::uint64_t at = 0;
            std::uint32_t timeline_events = 0, heard = 0;
            bool near = false;

            for (int step = 0; step < 400; ++step) {
                at += 200 + random() % 1300;
                const auto now = at + 7;
                const auto game = static_cast<std::uint32_t>(at);
                const auto action = random() % 24;

                if (action == 0) {
                    const auto press = one._readings["button"] == 0 ? 1 : 0;
                    one.set("button", press);
                    two.set("button", press);
                } else if (action == 1) {
                    near = !near;
                }

                if (near) {
                    merged.hear(3, -32, now, ++heard);
                    plain.hear(3, -32, now, heard);
                }

                merged.tick(at);
                plain.tick(at);

                if (action == 2) {
                    const auto battery = static_cast<std::int32_t>(random() % 120);
                    one.set("battery", battery);
                    two.set("battery", battery);
                    merged.play->input("check", {.now = now, .game = game});
                    plain.play->input("check", {.now = now, .game = game});
                } else if (action == 3) {
                    const std::array level{static_cast<std::uint8_t>(random() % 11)};
                    ++timeline_events;
                    merged.play->timeline_event(timeline_events, storm, level, {.now = now, .game = game});
                    plain.play->timeline_event(timeline_events, storm, level, {.now = now, .game = game});
                } else if (action == 4) {
                    merged.play->control();
                    plain.play->control();
                }

                require(merged.play->state() == plain.play->state(), "the same state at every step");
                require(merged.play->sequence() == plain.play->sequence(), "the same event sequences");
            }

            merged.play->control();
            live = plain.play->state();
            merged_records += merged.kinds().size();
            plain_records += plain.kinds().size();
            require(merged.kinds().size() < plain.kinds().size(), "fewer records merged");
        }

        Resident merged(load, a, false, nullptr, true), plain(load, b, false, nullptr, false);
        require(merged.play->state() == live && plain.play->state() == live, "both journals replay the same state");
        require(merged.play->sequence() == plain.play->sequence(), "and the same sequences");
        require(merged.actual() == std::pair(live, merged.play->sequence()) &&
                    plain.actual() == std::pair(live, plain.play->sequence()),
                "a root's actual view of either journal is the same state");
    }

    std::cout << "random play: " << merged_records << " records merged, " << plain_records << " unmerged\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_tick_tests <partial-packs/package.bin>");

    std::ifstream input(argv[1], std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(input), {}};
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("pack");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    periods(load);
    polling(load);
    bindings(load);
    merging(load);
    power_cut(load);
    same_as_unmerged(load);
    std::cout << "ticks, physical state, versions and merging passed\n";
}
