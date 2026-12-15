// A device that changes a shared value (docs/full-root.md): an altar of the raid-boss example, played
// by LocalPlay over a device journal, with the `W` records its hits leave.

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/local_play.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
namespace shared = bricks::tet::shared;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Play = partial::LocalPlay;
using R = Play::Result;

namespace {

constexpr tet::DeviceId own = 2, other = 3;
/// An altar's device adapter that hits only a boss of more than 500, whose slot is 0.
constexpr const char* gated_adapter = R"((function () {
    var api = __mjaculusModules["tet-bayou"], game = api.game("events\thit\t1\nglobal\thp\t0\t5");
    api.adapter(function () { return game.state.global.hp.get() > 500 ? game.events.hit() : undefined; }, {});
    api.renderer(function () {}, {});
})();)";
constexpr std::size_t hits = 4; ///< The altar's state field, after the four params.

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

struct Directory final {};

/// What loads the altar's class, and its setup row.
struct Package {
    std::function<std::unique_ptr<bayou::SessionGame>()> load;
    std::vector<bayou::SetupEntry> row;
};

/// One altar, over flash that outlives its restarts.
struct Altar {
    std::unique_ptr<bayou::SessionGame> game;
    Directory directory;
    DeviceJournal journal;
    partial::StateCarrier carrier;
    partial::Outbox outbox;
    partial::RecordUplink uplink;
    Play play;

    Altar(const Package& package, esp_partition_t& flash, bool fresh, std::size_t snapshot_every = 256)
        : game(package.load()), journal(&flash),
          carrier([] { return std::uint64_t{3}; }, std::span<const partial::LvarTable::Slot>{},
                  {.advertise_ms = 5000, .neighbors = {}}),
          play(*game, journal, carrier, outbox) {
        if (fresh)
            require(journal.start_session(Bytes{1}), "a session starts");

        uplink.open(5, own, journal, 0, 2);
        journal.use(&uplink);
        play.uploads = &uplink;
        play.snapshot_every = snapshot_every;
        play.open(5, own, {.mac = {0, 0, 0, 0, 0, own}, .session_seed = 9, .row = package.row});
    }

    ~Altar() {
        journal.use(nullptr);
    }

    R hit(std::uint32_t session) {
        return input("hit", session);
    }

    R input(const char* event, std::uint32_t session) {
        return play.input(event, {.now = session, .game = session, .session = session});
    }

    std::int32_t hp() {
        return play.shared()->shown(0);
    }

    std::string render() {
        const partial::Interactions::Live reads(play.interactions(), {});
        auto text = std::make_shared<std::string>();
        game->bind([text](tet::RenderApi& api) { api.method("text", [text](std::string shown) { *text = std::move(shown); }); });
        game->render(play.state(), {}, {}, {}, 0, &reads);
        return *text;
    }

    std::vector<std::uint8_t> kinds() {
        std::vector<std::uint8_t> out;
        journal.records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            out.push_back(bytes[0]);
            return true;
        });
        return out;
    }
};

shared::Write change(tet::DeviceId device, std::uint16_t number, std::uint32_t when, std::int32_t amount) {
    return {.device = device,
            .number = number,
            .when = when,
            .event = 1,
            .parts = {{.operation = shared::Operation::Add, .slot = 0, .amount = amount}}};
}

/// Devices that start together give their first signs of life apart.
void signs_of_life(const Package& package) {
    esp_partition_t flash(32 * 4096);
    Altar altar(package, flash, true);
    std::mt19937_64 random(1);
    Bytes output(tet::frame_bytes);
    std::uint64_t first = UINT64_MAX, last = 0;

    for (int i = 0; i < 20; ++i) {
        altar.uplink.open(5, own, altar.journal, random(), 2);
        std::uint64_t now = 0;

        while (!altar.uplink.poll(now, output))
            now += 100;

        first = std::min(first, now);
        last = std::max(last, now);
    }

    require(first >= 180'000 && last <= 240'000 && last - first > 30'000, "spread over three to four minutes");
}

void hitting(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true);
        require(altar.hp() == 1000 && altar.render() == "boss=1000 hits=0", "the boss starts whole");

        require(altar.hit(100) == R::Applied && altar.render() == "boss=900 hits=1", "a hit shows at once");
        require(*altar.play.shared()->write(own, 1) == change(own, 1, 100, -100), "and is held as a write");
        require(altar.kinds() == Bytes{'E', 'W'}, "which the journal has right after its event");
        require(altar.uplink.journaled() == 1, "and the root is sent the event alone");
        altar.journal.records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            require(bytes[0] != 'E' || partial::LocalRecords::event(bytes, *altar.game).write == 1, "which names it");
            return true;
        });

        // Others' writes come between ours, in the order they happened.
        require(altar.play.shared()->hold(change(other, 1, 50, 100)) && altar.hp() == 900, "a heal of a whole boss");
        require(altar.play.shared()->hold(change(other, 2, 150, 100)) && altar.hp() == 1000, "and of a hurt one");

        // An event happens after what its device heard, as the session clock may step back.
        require(altar.hit(90) == R::Applied && altar.play.shared()->write(own, 2)->when == 151,
                "a hit at 90, after the heal heard at 150");
        require(altar.play.shared()->hold(change(other, 3, 200, -850)) && altar.hp() == 50, "nearly dead");
        require(altar.hit(300) == R::Applied && altar.hp() == 0, "it stops at 0");
        require(altar.hit(400) == R::Refused && altar.play.value(hits) == 3 && altar.hp() == 0,
                "a dead boss is not hit");
    }

    // The device's own writes come back from its journal; others' are to be heard again.
    Altar altar(package, flash, false);
    require(altar.play.value(hits) == 3 && altar.hp() == 700 && altar.play.shared()->heard(own) == 3, "a restart");
    require(altar.kinds() == Bytes{'E', 'W', 'E', 'W', 'E', 'W'}, "which journals nothing again");
    require(altar.hit(80) == R::Applied && altar.play.shared()->write(own, 4)->when == 300, "it goes on from there");
}

/// A hit that is to leave the boss alive is refused if it would not, with all it would have changed.
void sparing(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true);
        const auto spare = [&](std::uint32_t session) {
            return altar.play.input("spare", {.now = session, .game = session, .session = session});
        };
        require(altar.play.shared()->hold(change(other, 1, 50, -799)) && spare(100) == R::Applied && altar.hp() == 101, "spared");
        require(spare(200) == R::Applied && altar.hp() == 1, "by one");
        require(spare(300) == R::Refused && altar.hp() == 1 && altar.kinds() == Bytes{'E', 'W', 'E', 'W'}, "not killed");
        require(altar.play.shared()->hold(change(other, 2, 350, 99)) && spare(400) == R::Refused && altar.hp() == 100, "just not");
    }

    Altar altar(package, flash, false);
    require(altar.hp() == 800 && altar.kinds() == Bytes{'E', 'W', 'E', 'W'}, "replay does not ask again");
}

/// Power lost at each write of a hit: after the restart the hit never happened, or its write is there, once.
void power_cuts(const Package& package) {
    std::size_t none = 0, whole = 0, mended = 0;

    for (int cut = 0; cut < 12; ++cut) {
        esp_partition_t flash(16 * 4096);
        {
            Altar altar(package, flash, true);
            flash.writes_until_failure = cut;

            try {
                altar.hit(100);
            } catch (const std::exception&) {
            }

            flash.writes_until_failure = -1;
        }

        std::size_t events = 0, writes = 0;
        DeviceJournal(&flash).records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            events += bytes[0] == partial::LocalRecords::event_kind;
            writes += bytes[0] == partial::LocalRecords::write_kind;
            return true;
        });

        mended += events == 1 && writes == 0;

        for (int restart = 0; restart < 2; ++restart) {
            Altar altar(package, flash, false);
            const auto expected = events ? Bytes{'E', 'W'} : Bytes{};
            require(altar.kinds() == expected && altar.hp() == (events ? 900 : 1000),
                    "an event and its write, or neither");
            require(!events || *altar.play.shared()->write(own, 1) == change(own, 1, 100, -100),
                    "the write of that event");
        }

        ++(events ? whole : none);
    }

    require(none && whole && mended, "every outcome occurs");
}

/// Writes outlive the snapshots that replay starts from, and are not reclaimed with the events until they are counted.
void snapshots(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true, 2);

        for (std::uint32_t i = 1; i <= 5; ++i)
            require(altar.hit(i) == R::Applied, "a hit");
    }

    Altar altar(package, flash, false, 2);
    require(altar.hp() == 500 && altar.play.shared()->heard(own) == 5 && altar.play.replayed() == 1,
            "after a snapshot");
    std::optional<bool> event, write;
    tet::AckFrame frame{.session = 5};
    frame.add({.owner = own, .sequence = 5, .epoch = 2});
    Bytes ack(tet::frame_bytes);
    ack.resize(*frame.write(ack));
    require(altar.uplink.receive(ack), "the root has every event");
    altar.journal.records([&](const auto& entry, std::span<const std::uint8_t> bytes, std::size_t) {
        auto& first = bytes[0] == 'W' ? write : event;

        if (!first)
            first = altar.uplink.discardable(entry, bytes);

        return true;
    });
    require(event == true && write == false, "an event may go, its write stays");
}

/// A device that lost its journal hears its old writes from others, which it numbers its new ones past.
void reflashed(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true);
        require(!altar.play.take(change(own, 2, 20, -100), 0), "not before the first");
        require(altar.play.take(change(own, 1, 10, -100), 0) && altar.play.take(change(own, 2, 20, -100), 0), "heard from others");
        require(!altar.play.take(change(own, 2, 20, -100), 0), "and once");
        require(altar.hit(30) == R::Applied && altar.hp() == 700, "its own comes on top");
        require(*altar.play.shared()->write(own, 3) == change(own, 3, 30, -100), "as the third");
    }

    Altar altar(package, flash, false);
    require(altar.hp() == 700 && altar.play.value(hits) == 1, "a restart has all three");
    require(altar.hit(40) == R::Applied && altar.hp() == 600 && altar.play.shared()->heard(own) == 4, "and goes on");
}

/// A device that lost its journal and plays before it hears its old writes: whichever first write the root hears counts.
void reflashed_and_played(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true);
        require(altar.hit(30) == R::Applied, "a new first write");
        require(!altar.play.take(change(own, 1, 10, -50), 0) && altar.hp() == 900, "the old first is not shown beside it");
        require(altar.play.take(change(own, 2, 20, -50), 0) && altar.hp() == 850, "the old second is");
        require(altar.hit(25) == R::Applied && *altar.play.shared()->write(own, 3) == change(own, 3, 30, -100),
                "the next is past both, in number and in time");
    }

    Altar altar(package, flash, false);
    require(altar.hp() == 750 && altar.hit(50) == R::Applied && altar.hp() == 650, "a restart has them");
}

/// The root has counted writes, and their records are gone or were never there.
void counted(const Package& package) {
    esp_partition_t flash(32 * 4096), reclaimed(32 * 4096);
    {
        Altar altar(package, flash, true, 2);
        altar.hit(10);
        altar.hit(20);
        altar.play.take({.number = 2, .values = {{.value = 800}}, .counters = {{own, 2}}}, 0);
        require(altar.hp() == 800 && altar.hit(30) == R::Applied && altar.hit(40) == R::Applied && altar.hp() == 600,
                "two are counted, two are not");
    }

    // Until the root answers again, its values are the last saved, and what it has not counted is on top.
    {
        Altar altar(package, flash, false, 1);
        require(altar.hp() == 600 && !altar.play.shared()->write(own, 2) && altar.play.shared()->write(own, 3), "a restart");
        require(altar.hit(5) == R::Applied && *altar.play.shared()->write(own, 5) == change(own, 5, 40, -100), "goes on");
        altar.play.take({.number = 1, .values = {{.value = 900}}, .counters = {{own, 1}}}, 0);
        const auto told = altar.play.answer(0);
        require(altar.hp() == 500 && told.number == 2 && told.values[0].value == 800 && told.counted(own) == 2,
                "an older answer is not taken, nor passed on with newer counters");
        altar.play.take({.number = 5, .values = {{.value = 500}}, .counters = {{own, 5}}}, 0);
        require(altar.hp() == 500 && altar.play.number() == 5, "a newer is");
        require(altar.hit(60) == R::Applied, "and its snapshot");
    }

    // Its journal once the root has counted them all and they are overwritten: the snapshot and the answer are all there is.
    {
        Altar altar(package, reclaimed, true);
        DeviceJournal(&flash).records([&](const auto&, std::span<const std::uint8_t> record, std::size_t) {
            if (record[0] == 'P')
                altar.journal.append(record);

            return true;
        });
        partial::LocalRecords::Bytes bytes;
        const shared::Confirmation answer{.number = 6, .values = {{.value = 700}}, .counters = {{own, 6}}};
        const auto starts = partial::LocalRecords::pages(answer);
        altar.journal.append(partial::LocalRecords::encode(answer, starts, 0, bytes));
    }

    Altar altar(package, reclaimed, false);
    require(altar.kinds().back() == 'A' && altar.play.shared()->heard(own) == 6 && altar.hp() == 700, "no write is left");
    require(altar.hit(1) == R::Applied && *altar.play.shared()->write(own, 7) == change(own, 7, 60, -100),
            "the next has the next number, and a time no earlier than the last");
}

/// The root counts a write the device never heard of, as one from before it lost its journal.
void counted_unheard(const Package& package) {
    esp_partition_t flash(32 * 4096);
    {
        Altar altar(package, flash, true);
        altar.hit(10);
        altar.play.take({.number = 3, .values = {{.value = 500}}, .counters = {{own, 3}}}, 0);
        require(altar.hit(20) == R::Applied && altar.hp() == 400 && altar.play.shared()->heard(own) == 4, "the fourth");
    }

    Altar altar(package, flash, false);
    require(altar.hp() == 400 && altar.play.shared()->counted(own) == 3 && altar.play.shared()->heard(own) == 4,
            "a restart shows the same");
}

/// The root counts into the writes a device out of memory has combined: it takes the rest of its own from its journal.
void combined(const Package& package) {
    constexpr std::uint16_t many = shared::Held::cap;
    esp_partition_t flash(64 * 4096);
    Altar altar(package, flash, true);
    auto& held = *altar.play.shared();

    for (std::uint16_t i = 1; i <= many; ++i)
        require(held.hold(change(other, i, i, 0)), "another's fill it");

    altar.hit(1000);
    altar.hit(1001);
    altar.hit(1002);
    require(held.combined() == 1 && held.writes() == many && altar.hp() == 700, "its own are combined");
    require(!held.write(own, 1) && altar.play.held(own, 1) == change(own, 1, 1000, -100) && !altar.play.held(own, 4),
            "and handed over from its journal");
    altar.play.take({.number = many + 1, .values = {{.value = 900}}, .counters = {{own, 1}, {other, many}}}, 0);
    require(held.heard(own) == 3 && held.write(own, 2) && altar.hp() == 700, "one is counted, the rest held again");
    require(altar.hit(1003) == R::Applied && held.heard(own) == 4 && altar.hp() == 600, "and on");
}

/// A session much longer than the journal: what the root has and has counted makes room.
void long_run(const Package& package) {
    constexpr std::uint16_t many = 4000;
    esp_partition_t flash(8 * 4096);
    {
        Altar altar(package, flash, true);

        for (std::uint16_t i = 1; i <= many; ++i) {
            require(altar.hit(i) == R::Applied, "a hit");
            altar.play.take({.number = i, .values = {{.value = 1000}}, .counters = {{own, i}}}, 1000u * i);
            tet::AckFrame frame{.session = 5};
            frame.add({.owner = own, .sequence = i, .epoch = 2});
            Bytes ack(tet::frame_bytes);
            ack.resize(*frame.write(ack));
            altar.uplink.receive(ack);
        }
    }

    Altar altar(package, flash, false);
    require(altar.play.value(hits) == many && altar.play.shared()->heard(own) == many, "all are there after a restart");
    altar.play.take({.number = many, .values = {{.value = 1000}}, .counters = {{own, many}}}, 0);
    require(altar.hit(many) == R::Applied && altar.hp() == 900, "it goes on");
    require(altar.play.shared()->heard(own) == many + 1, "with the next number");
}

/// A session much longer than the journal in which nothing shared happens any more.
void quiet_run(const Package& package) {
    constexpr std::uint32_t many = 2000;
    esp_partition_t flash(8 * 4096);
    {
        Altar altar(package, flash, true);

        for (std::uint16_t i = 1; i <= 2; ++i) {
            require(altar.hit(i) == R::Applied, "a hit");
            altar.play.take({.number = i, .values = {{.value = 1000 - 100 * i}}, .counters = {{own, i}, {other, 7}}}, 1000u * i);
        }

        for (std::uint32_t i = 1; i <= many; ++i) {
            require(altar.play.correct({.device = own, .number = i, .pause = 1}) == R::Applied, "a record");
            tet::AckFrame frame{.session = 5};
            frame.add({.owner = own, .sequence = 2 + i, .epoch = 2});
            Bytes ack(tet::frame_bytes);
            ack.resize(*frame.write(ack));
            altar.uplink.receive(ack);
        }
    }

    Altar altar(package, flash, false);
    require(altar.play.number() == 2 && altar.hp() == 800 && altar.play.answer(0).counted(other) == 7,
            "a restart has the last answer");
    bool goes = true;
    altar.journal.records([&](const auto& entry, std::span<const std::uint8_t> bytes, std::size_t) {
        if (bytes[0] == 'A')
            goes = altar.uplink.discardable(entry, bytes);

        return true;
    });
    require(!goes, "which is not overwritten");
    require(altar.hit(3) == R::Applied && altar.play.shared()->heard(own) == 3, "and goes on");
}

/// Power lost between an event and its write, which follows on one the saved answer does not tell of.
void numbered(const Package& package) {
    bool cut = false;

    for (int writes = 0; writes < 12; ++writes) {
        esp_partition_t flash(16 * 4096);
        {
            Altar altar(package, flash, true);
            altar.play.take({.number = 1, .values = {{.value = 900}}, .counters = {{own, 1}}}, 0);
            altar.play.take({.number = 2, .values = {{.value = 700}}, .counters = {{own, 3}}}, 1);
            flash.writes_until_failure = writes;

            try {
                altar.hit(100);
            } catch (const std::exception&) {
            }

            flash.writes_until_failure = -1;

            if (altar.kinds() != Bytes{'A', 'E'})
                continue;
        }

        cut = true;
        Altar altar(package, flash, false);
        require(altar.play.shared()->heard(own) == 4 && altar.play.shared()->write(own, 4), "the fourth is the fourth");
    }

    require(cut, "power was lost there");
}

/// A device adapter's `input` sees the value as the device shows it.
void input_reads(const Package& gated) {
    esp_partition_t flash(32 * 4096);
    Altar altar(gated, flash, true);

    for (std::uint32_t i = 1; i <= 5; ++i)
        require(altar.hit(i) == R::Applied, "a hit of more than 500");

    require(altar.hit(6) == R::Ignored && altar.hp() == 500, "which the adapter ignores at 500");
}

// The own-values fixture (test/fixtures/own-values): `up`, which `all` reads, and `taps`, a value of the game.

/// A member's state fields.
enum Member : std::size_t { Power, Up };

constexpr shared::Part raised{.operation = shared::Operation::Own, .slot = 0, .amount = 1};

/// A session running from 0, paused from `pause` on if given.
tet::Timeline timeline(std::optional<std::uint64_t> pause = {}) {
    tet::Timeline out{._entries = {{.type = tet::TimelineEntry::start}}};

    if (pause)
        out._entries.push_back({.type = tet::TimelineEntry::pause, .time = *pause});

    return out;
}

/// A member joins: its own values are written.
void join(Altar& altar) {
    altar.play.tick({.now = 10, .game = 10, .session = 10});
    require(altar.kinds() == Bytes{'W'}, "the device's own values as it joins");
}

/// Tells `altar` at session clock `now` of a pause at 1000, which it did not hear of then.
void hear_pause(Altar& altar, std::uint32_t now) {
    altar.play.late(timeline(1000), {.now = now, .game = now, .session = now});
}

/// An event that writes only the device's own value involves others, so a pause heard late does not undo it.
void own_write_in_late_pause(const Package& member) {
    esp_partition_t flash(32 * 4096);
    Altar altar(member, flash, true);
    join(altar);
    altar.play.late_pause = tet::Late::AtItsTime;
    altar.play.late(timeline(), {});
    require(altar.input("train", 500) == R::Applied && altar.input("train", 2500) == R::Applied &&
                altar.input("rise", 3000) == R::Applied,
            "two in a pause not heard of");
    require(altar.kinds() == Bytes{'W', 'E', 'E', 'E', 'W'}, "of which one is written");

    hear_pause(altar, 6000);
    require(altar.kinds()[5] == 'U' && altar.play.value(Power) == 1, "the device's own is undone");
    require(altar.play.value(Up) == 1, "what others count is not");
}

/// What the flash holds after `act` on a copy of `before`, its power lost at the write that leaves the journal ending in
/// records of `kinds`.
esp_partition_t cut_at(const Package& member, const esp_partition_t& before, const Bytes& kinds,
                       const std::function<void(Altar&)>& act) {
    for (int writes = 0; writes < 40; ++writes) {
        auto flash = before;
        {
            Altar altar(member, flash, false);
            altar.play.late_pause = tet::Late::AtItsTime;
            altar.play.late(timeline(), {});
            flash.writes_until_failure = writes;

            try {
                act(altar);
            } catch (const std::exception&) {
            }

            flash.writes_until_failure = -1;
        }

        Bytes found;
        DeviceJournal(&flash).records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            found.push_back(bytes[0]);
            return true;
        });

        if (found.size() >= kinds.size() && std::equal(kinds.rbegin(), kinds.rend(), found.rbegin()))
            return flash;
    }

    require(false, "power was lost there");
    std::abort();
}

/// Power lost between an event and its write: the restart makes it whole, with the device's own values.
void own_write_cut(const Package& member) {
    esp_partition_t flash(16 * 4096);
    {
        Altar altar(member, flash, true);
        join(altar);
        require(altar.input("train", 50) == R::Applied, "a power of one");
    }

    for (const auto* event : {"rise", "strike"}) {
        auto whole = flash;
        Altar lucky(member, whole, false);
        require(lucky.input(event, 100) == R::Applied, "an event");
        const auto expected = *lucky.play.shared()->write(own, 2);
        require(expected.parts.back() == raised, "which writes the device's own value");

        auto torn = cut_at(member, flash, {'E', 'E'}, [&](Altar& altar) { altar.input(event, 100); });

        for (int restart = 0; restart < 2; ++restart) {
            Altar altar(member, torn, false);
            require(altar.play.shared()->write(own, 2) == expected, "the same write");
            altar.play.tick({.now = 200, .game = 200, .session = 200});
            require(altar.kinds() == Bytes{'W', 'E', 'E', 'W'}, "and no other");
        }
    }
}

/// The same with a number past writes that only an answer not saved told of: none of theirs is used again.
void own_write_cut_unheard(const Package& member) {
    esp_partition_t flash(16 * 4096);
    {
        Altar altar(member, flash, true);
        join(altar);
    }

    auto torn = cut_at(member, flash, {'A', 'E'}, [](Altar& altar) {
        altar.play.take({.number = 1, .values = {{.value = 0}}, .counters = {{own, 1}}}, 0);
        altar.play.take({.number = 2, .values = {{.value = 0}}, .counters = {{own, 3}}}, 1);
        altar.input("rise", 100);
    });
    Altar altar(member, torn, false);
    altar.play.tick({.now = 200, .game = 200, .session = 200});
    const auto write = altar.play.shared()->write(own, 4);
    require(write && write->parts == std::vector<shared::Part>{raised} && altar.play.shared()->heard(own) == 4,
            "the fourth is the fourth");
}

/// Power lost after a `U`, before its `P`: the records that follow ran on the state it rebuilt, and replay on it.
void write_cut_after_late_pause(const Package& member) {
    esp_partition_t flash(16 * 4096);
    {
        Altar altar(member, flash, true);
        join(altar);
        require(altar.input("train", 500) == R::Applied, "before the pause");
    }

    const auto late = cut_at(member, flash, {'E', 'E', 'U'}, [](Altar& altar) {
        altar.input("train", 2500);
        hear_pause(altar, 6000);
    });

    auto torn = cut_at(member, late, {'U', 'E'}, [](Altar& altar) {
        require(altar.play.value(Power) == 1, "one is undone");
        altar.input("strike", 7000);
    });
    Altar altar(member, torn, false);
    const auto write = altar.play.shared()->write(own, 2);
    require(altar.play.value(Power) == 1 && write && write->when == 7000, "the write is made again");
    require(write->parts == std::vector<shared::Part>{{.operation = shared::Operation::Add, .slot = 0, .amount = 1}, raised},
            "by the power the device had");
}

/// As above, with an event that the state as it first ran would refuse.
void event_after_late_pause(const Package& member) {
    esp_partition_t flash(16 * 4096);
    {
        Altar altar(member, flash, true);
        join(altar);
    }

    auto late = cut_at(member, flash, {'E', 'U'}, [](Altar& altar) {
        altar.input("train", 2500);
        hear_pause(altar, 6000);
    });

    for (int restart = 0; restart < 3; ++restart) {
        Altar altar(member, late, false);
        require(altar.play.value(Power) == (restart ? 1u : 0u), "the state goes on from the rebuilt one");
        require(altar.input("first", 7000 + restart) == (restart ? R::Refused : R::Applied), "a first once");
    }
}

/// A reaction that wrote a value of the game, which the build refuses, would name no event, nor the time of the last.
void staged_afresh(const Package& sharing) {
    esp_partition_t flash(16 * 4096);
    Altar altar(sharing, flash, true);
    join(altar);
    require(altar.input("train", 500) == R::Applied, "an event that writes nothing");
    const Bytes storm{1};
    require(altar.play.timeline_event(1, 1, storm, {.now = 600, .game = 600, .session = 600}) == R::Applied, "a reaction");
    const auto write = altar.play.shared()->write(own, 2);
    require(write && write->event == 0 && write->when == 10, "a write of its own");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 3, "usage: shared_play_tests <raid-boss package.bin> <own-values package.bin>");
    bricks::tet::MemoryFileStore library_files(64 * 4096);
    tet::Library library(library_files);

    // The class `name` of the package in `path`, with `adapter` for its own if given, and its logic through `change`.
    const auto package_of = [&](const char* path, const char* name, const char* adapter = nullptr,
                                const std::function<std::string(std::string)>& change = {}) {
        std::ifstream input(path, std::ios::binary);
        const auto id = library.put(Bytes{std::istreambuf_iterator<char>(input), {}});
        const auto index = tet::decode_package_index(library.package_source(id));
        Package out{.load =
                        [&library, id, index, name, adapter, change] {
                            const auto of = *index.find_class(name);
                            const auto range = *index.adapter_range(of, "generic");
                            const tet::PackageCode code = [&](tet::PackageIndex::Range at) {
                                const auto adapts = at.offset == range.offset;

                                if (adapts && adapter)
                                    return std::string(adapter);

                                const auto text = library.package_code(id)(at);
                                return change && !adapts ? change(text) : text;
                            };
                            return bayou::load_class<bayou::SessionGame>(index, code, of, range,
                                                                         bayou::SessionGame::arena_bytes);
                        },
                    .row = {}};

        for (const auto& key : index.keys)
            out.row.push_back({.key = key.key, .value = 100});

        return out;
    };
    const auto package = package_of(argv[1], "altar");
    const auto gated = package_of(argv[1], "altar", gated_adapter);
    const auto member = package_of(argv[2], "member");
    const auto sharing = package_of(argv[2], "member", nullptr, [](std::string logic) {
        const std::string reaction = "n.set(0, 0);";
        const auto at = logic.find(reaction);
        require(at != std::string::npos, "the reaction to a storm");
        return logic.replace(at, reaction.size(), "n.set(0, 1, 4);");
    });

    signs_of_life(package);
    hitting(package);
    sparing(package);
    power_cuts(package);
    snapshots(package);
    reflashed(package);
    reflashed_and_played(package);
    counted(package);
    counted_unheard(package);
    combined(package);
    long_run(package);
    quiet_run(package);
    numbered(package);
    input_reads(gated);
    own_write_in_late_pause(member);
    own_write_cut(member);
    own_write_cut_unheard(member);
    write_cut_after_late_pause(member);
    event_after_late_pause(member);
    staged_afresh(sharing);
    std::cout << "writes to shared values passed\n";
}
