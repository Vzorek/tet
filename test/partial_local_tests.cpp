// A device's own play in games with a partial root: Outbox, its journal records and LocalPlay on the device journal, on
// the golden package (docs/architecture.md, steps 6 and 6b).

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/late_entries.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "support/neighborhood.hpp"
#include "support/payloads.hpp"

#include <array>
#include <fstream>
#include <functional>
#include <iostream>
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

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

template <class Call> bool throws(Call&& call) {
    try {
        call();
    } catch (const std::exception&) {
        return true;
    }

    return false;
}

Bytes read_hex(const std::string& path) {
    std::ifstream input(path);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    Bytes out;

    for (std::size_t i = 0; i + 1 < text.size() && text[i] != '\n'; i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));

    return out;
}

/// One u8 request value (claim: team), 1 or 0.
constexpr std::array<std::uint8_t, 1> one{1}, zero{0};

/**
 * Record layouts without a package: an event, rule or reaction carries 17 bytes (a u8, a u32, a u16, a device id and a
 * u32 time); transaction 1's initiator sends a u16 and a u8.
 */
struct Layouts {
    using Entry = bayou::SessionGame::Entry;
    bayou::TransactionSide side{.type = 1, .data_count = 2, .data = {{{.max = 65'535}, {.max = 255}}}};

    std::optional<std::size_t> record_bytes(Entry, std::uint32_t code) const {
        return code == 0 ? std::nullopt : std::optional<std::size_t>(17);
    }

    std::optional<std::size_t> input_bytes(Entry entry, std::uint32_t code) const {
        return record_bytes(entry, code);
    }

    std::optional<std::size_t> data_bytes(Entry entry, std::uint32_t type) const {
        return entry == Entry::Respond && type == side.type ? std::optional(side.data_bytes()) : std::nullopt;
    }

    const bayou::TransactionSide* transaction(std::uint32_t type, bayou::TransactionRole) const {
        return type == side.type ? &side : nullptr;
    }

    bool shares() const {
        return false;
    }
};

/// The frame an Airtime source wrote, or nothing.
std::optional<Bytes> sent(partial::Outbox& outbox, std::uint64_t now) {
    Bytes out(tet::frame_bytes);
    const auto frame = outbox.poll(now, out);

    if (!frame)
        return std::nullopt;

    require(!frame->nearby, "requests go by Flood");
    out.resize(frame->bytes);
    return out;
}

std::vector<std::uint32_t> sequences(const Bytes& bytes) {
    const auto frame = partial::RequestFrame::read(bytes);
    require(frame.has_value(), "a request frame decodes");
    std::vector<std::uint32_t> out;

    for (std::size_t i = 0; i < frame->requests.count(); ++i)
        out.push_back(frame->first + static_cast<std::uint32_t>(i));

    return out;
}

Bytes ack(std::uint32_t session, std::uint32_t owner, std::uint32_t sequence) {
    tet::AckFrame frame{.session = session};
    frame.add({.owner = owner, .sequence = sequence});
    Bytes out(tet::frame_bytes);
    out.resize(*frame.write(out));
    return out;
}

void outbox() {
    partial::Outbox box;
    box.open(3, 7);
    require(!sent(box, 0), "nothing to send");
    require(box.push(1, one) == 1u && box.push(1, zero) == 2u, "sequences count from 1");
    require(sequences(*sent(box, 0)) == std::vector<std::uint32_t>{1, 2}, "the oldest and those after it, at once");

    // Retries after 1 s, doubling to 8 s.
    std::vector<std::uint64_t> times;

    for (std::uint64_t now = 1; now <= 30'000 && times.size() < 5; ++now) {
        if (sent(box, now))
            times.push_back(now);
    }

    require(times == std::vector<std::uint64_t>{1000, 3000, 7000, 15'000, 23'000}, "1 s, 2 s, 4 s, 8 s, 8 s");

    // Acks are cumulative and for this owner and run only; what is left goes out again at once.
    require(box.push(1, one) == 3u, "a third");
    require(box.receive(ack(4, 7, 3)) && box.requests().size() == 3, "another session's ack is ignored");
    require(box.receive(ack(3, 8, 3)) && box.requests().size() == 3, "another owner's ack is ignored");
    require(box.receive(ack(3, 7, 2)) && box.requests().size() == 1 && box.acked() == 2, "acked up to 2");
    require(sequences(*sent(box, 23'001)) == std::vector<std::uint32_t>{3}, "the rest at once");
    require(!box.receive(Bytes{partial::StateFrame::tag}), "not an ack frame");

    // At most 64 unacknowledged.
    for (std::uint32_t i = 0; i < partial::Outbox::capacity - 1; ++i)
        require(box.push(1, one).has_value(), "room");

    require(box.full() && !box.push(1, one), "one more is refused");

    // A restart: the journal's counters and unsynced requests, resent from the oldest.
    partial::Outbox restarted;
    restarted.open(3, 7, box.made(), 2);

    for (const auto& request : box.requests())
        require(restarted.restore(request), "requests restore in order");

    require(!restarted.restore(box.requests()[0]), "a request already restored is refused");
    require(sequences(*sent(restarted, 0)).front() == 3, "after a restart it sends again from the oldest");

    // A sequence is a u32 and never wraps: the 4,294,967,295th request is the last.
    partial::Outbox last;
    last.open(3, 7, partial::max_request_sequence - 1);
    require(last.push(1, one) == partial::max_request_sequence && !last.push(1, one),
            "no request past the last");
}

/// A device: one partition and its journal, with a started session.
DeviceJournal& started(std::optional<DeviceJournal>& journal, esp_partition_t& flash) {
    journal.emplace(&flash);
    require(journal->start_session(Bytes{1}), "a session starts");
    return *journal;
}

void local_records() {
    using Records = partial::LocalRecords;
    const Layouts game;
    Records::Bytes bytes;

    // Each record round-trips at its widths, with no counts; values run to the record's end. A device id travels as
    // its six bytes.
    const auto data = tet::test::bytes({{5, 1}, {70'000}, {65'535, 2}, {0x0002'0000'1234, 6}, {9000}});
    const auto encoded_event = Records::encode(Records::Event{.code = 4, .values = data, .made = 77'000}, bytes);
    require(encoded_event.size() == 6 + 17,
            "an event's values take their widths after its session clock: 1 + 4 + 2 + 6 + 4 bytes");
    const auto event = Records::event(encoded_event, game);
    require(event.code == 4 && event.made == 77'000 && std::ranges::equal(event.values, data), "an event");
    require(throws([&] { Records::event(encoded_event.first(encoded_event.size() - 1), game); }),
            "a record that ends inside its values is malformed");
    const auto timeline_event = Records::timeline_event(
        Records::encode(Records::TimelineEvent{.number = 3, .type = 2, .game_time = 9000, .reacted = true, .data = data},
                        bytes),
        game);
    require(timeline_event.number == 3 && timeline_event.type == 2 && timeline_event.game_time == 9000 &&
                timeline_event.reacted && std::ranges::equal(timeline_event.data, data),
            "a timeline event");

    const std::array<Records::Firing, 2> firings{Records::Firing{.code = 1, .values = data},
                                                 Records::Firing{.code = 2, .values = data}};
    std::array<Records::Firing, 2> firings_out{};
    const auto run = Records::run(
        *Records::encode(Records::Run{.count = Records::max_periods, .firings = firings}, bytes), game, firings_out);
    require(run.count == Records::max_periods && run.firings.size() == 2 && run.firings[1].code == 2 &&
                std::ranges::equal(run.firings[1].values, data),
            "a C record: its firings to the record's end, each its code's bytes");

    require(!Records::encode(Records::Run{.count = Records::max_periods + 1, .firings = firings}, bytes),
            "a C record's period count is a u16");

    partial::Outbox::Request request{.sequence = partial::max_request_sequence, .type = 1, .data = data};
    const auto back = Records::request(Records::encode(request, bytes));
    require(back.sequence == request.sequence && back.type == 1 && back.data == request.data, "a request");

    // The worst cases: a request with the most data a frame carries, a snapshot of a whole state's bytes.
    partial::Outbox::Request largest{
        .sequence = partial::max_request_sequence, .type = 255, .data = Bytes(partial::Outbox::max_data_bytes, 0x7f)};
    require(Records::encode(largest, bytes).size() == Records::max_request_bytes, "the largest request");
    std::array<std::uint8_t, Records::state_bytes> full{};
    full.fill(0xff);
    // The most timeline events underway, each with the widest data a lasting one has.
    struct Widest {
        enum class Entry { Reaction };

        std::optional<std::size_t> data_bytes(Entry, std::uint8_t) const {
            return bayou::Ongoing::max_data;
        }
    };
    bayou::OngoingEvents underway(bayou::Ongoing::max);

    for (std::size_t i = 0; i < underway.size(); ++i)
        underway[i] = {.number = static_cast<std::uint32_t>(0xffff - i), .type = 0xff, .started = i % 2 == 0,
                       .data = std::vector<std::uint8_t>(bayou::Ongoing::max_data, 0xff)};

    const Records::Snapshot worst{.next_sequence = 0xffffffffu,
                                  .timeline_events = 0xffffu,
                                  .made = partial::max_request_sequence,
                                  .uploads = 0xffffffffu,
                                  .corrected = 0xffffffffu,
                                  .ongoing = underway,
                                  .state = full};
    const auto encoded = Records::encode(worst, std::span<std::uint8_t>(bytes));
    bayou::OngoingEvents decoded;
    require(encoded && encoded->size() <= Records::max_snapshot_bytes &&
                std::ranges::equal(Records::snapshot(*encoded, Widest{}, decoded).state, full) && decoded.size() == underway.size() &&
                std::ranges::equal(decoded.back().data, underway.back().data) && decoded[1].started == false,
            "the worst-case snapshot round-trips, with the timeline events underway");

    // A record torn at any write is dropped whole; the records before it survive.
    std::size_t lost = 0, kept = 0;

    for (int writes = 0; writes < 8; ++writes) {
        esp_partition_t torn(16 * 4096);
        {
            std::optional<DeviceJournal> journal;
            started(journal, torn).append(Records::encode(Records::Event{.code = 1, .values = data}, bytes));
            torn.writes_until_failure = writes;

            try {
                journal->append(Records::encode(Records::Event{.code = 2, .values = data}, bytes));
            } catch (const std::exception&) {
            }

            torn.writes_until_failure = -1;
        }

        DeviceJournal journal(&torn);
        std::vector<std::uint8_t> codes;
        journal.records([&](const auto&, std::span<const std::uint8_t> record, std::size_t) {
            codes.push_back(Records::event(record, game).code);
            return true;
        });

        require(codes == std::vector<std::uint8_t>{1} || codes == std::vector<std::uint8_t>{1, 2},
                "a torn record is dropped, never half read");
        lost += codes.size() == 1;
        kept += codes.size() == 2;
    }

    require(lost && kept, "some writes tore the record and some completed it");
}

/// The golden package's player and the codes it uses.
constexpr std::uint32_t team_key = 0xdd0e9ae0, best = 131074, points = 131075;
enum Word : std::size_t { Team, Carrying, Cheer, Finished, Picks, CelebrateDue, Best, PointsRed, PointsBlue };

const std::array slots{
    partial::LvarTable::Slot{.code = best, .key = 0, .kind = bayou::LvarKind::Max, .max = 300},
    partial::LvarTable::Slot{.code = points, .key = 0, .kind = bayou::LvarKind::Counter},
    partial::LvarTable::Slot{.code = points, .key = 1, .kind = bayou::LvarKind::Counter},
};

/// Residents' MACs are their owner ids; class 1 (player) is owners 1–8.
struct Setup final {};

/// A player hears players, which advertise every 5 s and leave after 20 s, as the defaults are; a player's beacon is
/// its `carrying`, `width` bytes.
partial::Neighborhood::Plan players(std::uint8_t width) {
    return {.capacity = 8, .leave_ms = {20'000}, .fields = {{{.code = 65538, .width = width, .min = 0}}}};
}

/// One resident: its class, carrier, outbox and play, over a device journal that outlives restarts.
struct Resident {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    partial::Outbox outbox;
    std::unique_ptr<Play> play;

    Resident(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh) {
        game = load();

        if (fresh)
            started(journal, flash);
        else
            journal.emplace(&flash);

        carrier = std::make_unique<partial::StateCarrier>(
            [] { return std::uint64_t{3}; }, slots,
            partial::StateCarrier::Plan{.advertise_ms = 5000, .neighbors = players(game->placement(Carrying).width)});
        play = std::make_unique<Play>(*game, *journal, *carrier, outbox);
        const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}};
        play->open(5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .session_seed = 9, .row = row});
    }

    /// A frame from owner `from` (heard from its own device) with a carrying value and a points component.
    void hear(std::uint32_t from, std::uint32_t carrying, std::uint32_t blue_points, std::uint64_t now) {
        partial::StateFrame frame{.session = 5, .sequence = 1};
        const auto width = game->placement(Carrying).width;
        std::array<std::uint8_t, 4> beacon{};
        bayou::store_value(beacon, {.offset = 0, .width = width}, carrying);
        frame.advertise(std::span(beacon).first(width));
        frame.add(partial::StateFrame::Component{.owner = from, .slot = 2, .value = blue_points});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes, carrier->lvars().widths()));
        require(carrier->receive(from, bytes, now), "a state frame");
    }
};

void local_play(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    using R = Play::Result;
    Play::State before_restart{};
    {
        Resident resident(load, flash, true);
        auto& play = *resident.play;
        require(play.value(Team) == 1 && play.sequence() == 1, "a fresh start from the setup");

        // pick: carrying is a neighborhood field, picks a local Sum, a number field; both words of the state.
        require(play.input("pick", {.now = 10, .game = 10}) == R::Applied, "pick");
        require(play.value(Carrying) == 1 && play.value(Picks) == 1 && play.sequence() == 2, "picked");

        // score needs a neighbour carrying; its contribution reaches the carrier's table as this resident's component.
        require(play.input("score", {.now = 20, .game = 20}) == R::Refused, "nobody near carries");
        resident.hear(3, 1, 4, 20);
        require(play.input("score", {.now = 30, .game = 30}) == R::Applied, "scored");
        const auto blue = *resident.carrier->lvars().slot_of(points, 1);
        require(play.value(PointsBlue) == 1 && resident.carrier->lvars().value(blue) == 5 &&
                    resident.carrier->lvars().value(0) == 120,
                "own components join the table: 4 heard + 1 own, best 120");

        // claim reads the joined points as a threshold, then sends a request to the outbox.
        require(play.input("claim", {.now = 40, .game = 40}) == R::Refused, "5 points are not 10");
        resident.hear(3, 1, 9, 40);
        require(play.input("claim", {.now = 50, .game = 50}) == R::Applied, "claimed");
        require(resident.outbox.requests().size() == 1 && resident.outbox.made() == 1, "a request waits for its ack");

        // Timeline events apply in order only; won's reaction finishes and schedules the celebration from its game
        // time.
        const auto won = tet::test::bytes({{7, 2}, {300, 2}, {1, 1}});
        require(play.timeline_event(2, 2, won, {.now = 60, .game = 5000}) == R::Ignored,
                "timeline event 2 before timeline event 1");
        require(play.timeline_event(1, 1, zero, {.now = 60, .game = 5000}) == R::Applied,
                "bonus: no reaction");
        require(play.timeline_event(2, 2, won, {.now = 70, .game = 5000}) == R::Applied, "won");
        require(play.timeline_event(2, 2, won, {.now = 80, .game = 5000}) == R::Ignored, "won again");
        require(play.value(Finished) == 1 && play.value(CelebrateDue) == 6000 && play.timeline_events() == 2,
                "finished");
        require(play.due({.now = 90, .game = 5999}) == R::Ignored, "not due yet");
        require(play.due({.now = 100, .game = 6000}) == R::Applied && play.value(Cheer) == 1, "celebrated");

        // A scored-out resident no longer scores: its own field, atMost.
        require(play.input("score", {.now = 110, .game = 6010}) == R::Refused, "finished residents do not score");
        before_restart = play.state();
    }

    // After a restart the resident replays its journal, not its device adapter, and reaches the same state; the claim's
    // `R` record is not synced, so the claim is sent again.
    {
        Resident resident(load, flash, false);
        // Four events and two timeline events took the numbers 1 to 6.
        require(resident.play->state() == before_restart && resident.play->sequence() == 7 &&
                    resident.play->timeline_events() == 2,
                "the same state, sequence and timeline events after a restart");
        require(resident.outbox.requests().size() == 1 && resident.outbox.requests()[0].sequence == 1,
                "the unacknowledged claim waits again");
        require(sequences(*sent(resident.outbox, 1000)) == std::vector<std::uint32_t>{1}, "and is resent");

        // The root's ack marks its record synced in place.
        require(resident.outbox.receive(ack(5, 2, 1)) && resident.outbox.requests().empty(), "acked");
        require(!resident.journal->log().get_unsynced(), "no request waits in the journal");
    }

    // A restart after the ack resends nothing; replay still counts the claim.
    Resident resident(load, flash, false);
    require(resident.outbox.requests().empty() && resident.outbox.made() == 1 && resident.outbox.acked() == 1 &&
                !sent(resident.outbox, 0),
            "an acked request is not resent");
    require(resident.play->state() == before_restart, "the same state again");
}

/// The resident's next state frame, as a neighbour that hears it from the resident's own MAC takes its beacon.
partial::Neighborhood::Heard beacon(Resident& resident, partial::Neighborhood& neighbour, std::uint64_t now) {
    Bytes bytes(tet::frame_bytes);
    const auto sent = resident.carrier->poll(now, bytes);
    require(sent.has_value(), "a state frame goes out");
    bytes.resize(sent->bytes);

    const auto frame = partial::StateFrame::read(bytes, resident.carrier->lvars().widths());
    require(frame.has_value(), "a state frame decodes");
    return neighbour.hear(resident.carrier->owner(), 0, frame->sequence, frame->beacon(), std::nullopt, now);
}

void beacon_sequence(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    using R = Play::Result;
    using Heard = partial::Neighborhood::Heard;
    partial::Neighborhood neighbour(players(load()->placement(Carrying).width));
    {
        Resident resident(load, flash, true);
        require(beacon(resident, neighbour, 0) == Heard::Entered, "the first beacon");
        require(beacon(resident, neighbour, 5000) == Heard::Same, "nothing changed: still near");

        // A reaction changes the state as an event does, so neighbours must take the beacon after it as news.
        require(resident.play->timeline_event(1, 1, zero, {.now = 6000, .game = 6000}) == R::Applied,
                "bonus");
        require(resident.play->timeline_event(2, 2, tet::test::bytes({{7, 2}, {300, 2}, {1, 1}}), {.now = 6000, .game = 6000}) ==
                    R::Applied,
                "won");
        require(beacon(resident, neighbour, 10'000) == Heard::Newer, "the beacon after a reaction is news");
    }

    // A restarted resident beacons from where it was, within the neighbour's 20 s memory, and is heard.
    Resident resident(load, flash, false);
    require(beacon(resident, neighbour, 12'000) == Heard::Same, "after a restart: the same beacon, not an older one");
    require(resident.play->input("pick", {.now = 13'000, .game = 13'000}) == R::Applied, "pick");
    require(beacon(resident, neighbour, 13'000) == Heard::Newer &&
                tet::test::heard_by(neighbour, bayou::Observation::NeighborhoodMax, 65538, 13'000) == 1,
            "and its next change is news");
}

void outbox_bounds(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    using R = Play::Result;
    constexpr std::uint32_t capacity = partial::Outbox::capacity;
    {
        Resident resident(load, flash, true);
        resident.hear(3, 1, 10, 0);

        for (std::uint64_t i = 0; i < capacity; ++i)
            require(resident.play->input("claim", {.now = i, .game = 0}) == R::Applied, "claims while there is room");

        const auto state = resident.play->state();
        require(resident.play->input("claim", {.now = 99, .game = 0}) == R::Full &&
                    resident.play->sequence() == capacity + 1 && resident.play->state() == state,
                "one more unacked request refuses its event");

        // Once acked, as many more fit; a restart then still holds only what the journal leaves unacked.
        require(resident.outbox.receive(ack(5, 2, capacity)) && resident.outbox.requests().empty(), "acked");

        for (std::uint64_t i = 0; i < capacity; ++i)
            require(resident.play->input("claim", {.now = 100 + i, .game = 0}) == R::Applied, "as many more");

        for (std::uint64_t i = 0; i < 40; ++i)
            require(resident.play->input("pick", {.now = 200 + i, .game = 0}) == R::Applied, "picks");
    }

    Resident resident(load, flash, false);
    require(resident.outbox.requests().size() == capacity && resident.outbox.requests()[0].sequence == capacity + 1 &&
                resident.outbox.made() == 2 * capacity,
            "after a restart: exactly the unsynced claims, not every claim");
    require(resident.play->value(Picks) == 40 && resident.play->sequence() == 2 * capacity + 41, "every event replayed");
    resident.hear(3, 1, 10, 0);
    require(resident.play->input("claim", {.now = 300, .game = 0}) == R::Full, "and still no more");
}

/// A device that made the session's 4,294,967,295 requests stops at the next one with `Error::Requests`: a sequence
/// never wraps. The count comes from a `P` record forged one short of it.
void requests_exhausted(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    {
        Resident resident(load, flash, true);
        require(resident.play->input("pick", {.now = 0, .game = 0}) == Play::Result::Applied, "a pick");
        const auto state = resident.play->state();
        const partial::LocalRecords::Snapshot snapshot{.next_sequence = resident.play->sequence(),
                                                       .made = partial::max_request_sequence - 1,
                                                       .state = std::span(state).first(resident.game->state_bytes())};
        std::array<std::uint8_t, partial::LocalRecords::max_snapshot_bytes> bytes{};
        require(resident.journal->append(*partial::LocalRecords::encode(snapshot, bytes)).has_value(), "a forged P");
    }

    Resident resident(load, flash, false);
    resident.hear(3, 1, 10, 0);
    require(resident.outbox.made() == partial::max_request_sequence - 1, "one short made");
    require(resident.play->input("claim", {.now = 1, .game = 0}) == Play::Result::Applied &&
                resident.outbox.made() == partial::max_request_sequence,
            "the last request");

    try {
        resident.play->input("claim", {.now = 2, .game = 0});
        require(false, "one past the last");
    } catch (const tet::HardError& error) {
        require(error.code() == tet::Error::Requests, "stops with Error::Requests");
    }

    require(resident.outbox.made() == partial::max_request_sequence && resident.play->value(Picks) == 1,
            "and changes nothing");
}

/// Picks until `count` events are journaled.
void picks(Resident& resident, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i)
        require(resident.play->input("pick", {.now = i, .game = 0}) == Play::Result::Applied, "a pick");
}

void snapshots(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // Without a snapshot a restart replays every record; with one, only those after it, to the same state.
    esp_partition_t short_run(64 * 4096), long_run(64 * 4096);
    Play::State before{};
    {
        Resident resident(load, short_run, true);
        picks(resident, 200);
    }
    {
        Resident resident(load, long_run, true);
        resident.hear(3, 1, 10, 0);
        require(resident.play->input("claim", {.now = 0, .game = 0}) == Play::Result::Applied, "a claim before");
        picks(resident, 300);
        before = resident.play->state();
    }

    Resident fresh(load, short_run, false);
    require(fresh.play->replayed() == 200 && fresh.play->value(Picks) == 200, "no snapshot: all 200 replayed");

    // The claim's E and R records and 254 picks make 256 records; the snapshot follows them.
    Resident resident(load, long_run, false);
    require(resident.play->state() == before && resident.play->sequence() == 302, "the same state from the snapshot");
    require(resident.play->replayed() == 301 - (Play::snapshot_records - 1), "only the records after it replayed");
    require(resident.outbox.requests().size() == 1 && resident.outbox.requests()[0].sequence == 1,
            "the claim from before the snapshot still waits");
}

void power_cut_before_request(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // Each write of a claim, power lost there: after a restart the claim either never happened or waits in the
    // outbox with its `R` record, journaled again at boot when the cut fell between the event and its request.
    std::size_t none = 0, waiting = 0, rejournaled = 0;

    for (int cut = 0; cut < 12; ++cut) {
        esp_partition_t flash(16 * 4096);
        {
            Resident resident(load, flash, true);
            resident.hear(3, 1, 10, 0);
            flash.writes_until_failure = cut;

            try {
                resident.play->input("claim", {.now = 0, .game = 0});
            } catch (const std::exception&) {
            }

            flash.writes_until_failure = -1;
        }

        std::size_t events = 0, requests = 0;
        DeviceJournal(&flash).records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            events += bytes[0] == partial::LocalRecords::event_kind;
            requests += bytes[0] == partial::LocalRecords::request_kind;
            return true;
        });

        rejournaled += events == 1 && requests == 0;
        Resident resident(load, flash, false);

        if (resident.play->sequence() == 1) {
            require(resident.outbox.requests().empty() && resident.outbox.made() == 0, "no claim, no request");
            ++none;
        } else {
            require(resident.play->sequence() == 2 && resident.outbox.requests().size() == 1 &&
                        resident.outbox.requests()[0].handle.has_value(),
                    "the claim and its journaled request");
            ++waiting;
        }

        Resident again(load, flash, false);
        require(again.outbox.requests().size() == resident.outbox.requests().size(), "journaled once, not twice");
    }

    require(none && waiting && rejournaled, "both outcomes occur, and a cut between event and request");
}

void full_journal(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // A game with a partial root keeps its records for the session, so the ring fills; then the resident refuses input and
    // says so.
    esp_partition_t flash(4 * 4096);
    std::uint32_t applied = 0;
    Play::State state{};
    {
        Resident resident(load, flash, true);

        while (resident.play->input("pick", {.now = applied, .game = 0}) == Play::Result::Applied)
            ++applied;

        state = resident.play->state();
        require(applied > 100 && resident.play->full(), "the journal fills and the resident says so");
        require(resident.play->input("pick", {.now = 0, .game = 0}) == Play::Result::Full &&
                    resident.play->timeline_event(1, 1, zero, {.now = 0, .game = 0}) == Play::Result::Full &&
                    resident.play->state() == state,
                "no more input or timeline events");
    }

    Resident again(load, flash, false);
    require(again.play->state() == state && again.play->value(Picks) == applied, "every accepted pick survives");
    require(again.play->input("pick", {.now = 0, .game = 0}) == Play::Result::Full && again.play->full(),
            "still full after a restart, until a new session");
}

void reopen(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // Opening again in the same session rebuilds the same play from the journal, as RootPlay does.
    esp_partition_t flash(32 * 4096);
    Resident resident(load, flash, true);
    auto& play = *resident.play;
    const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}};
    const bayou::SetupContext setup{.mac = {0, 0, 0, 0, 0, 2}, .session_seed = 9, .row = row};
    resident.hear(3, 1, 10, 0);
    require(play.input("pick", {.now = 1, .game = 1}) == Play::Result::Applied &&
                play.input("claim", {.now = 2, .game = 2}) == Play::Result::Applied &&
                play.timeline_event(1, 1, zero, {.now = 3, .game = 3}) == Play::Result::Applied,
            "a pick, a claim and a timeline event");
    const auto state = play.state();

    play.open(5, 2, setup, row);
    require(play.state() == state && play.sequence() == 4 && play.timeline_events() == 1 && play.replayed() == 3,
            "the same play after opening again");
    std::size_t journaled = 0;
    resident.journal->records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
        journaled += bytes[0] == partial::LocalRecords::request_kind;
        return true;
    });
    require(resident.outbox.requests().size() == 1 && resident.outbox.made() == 1 && journaled == 1,
            "the unacknowledged claim, once, and journaled once");
    require(play.input("pick", {.now = 4, .game = 4}) == Play::Result::Applied && play.sequence() == 5,
            "and it plays on");

    // A session switch: the journal starts a new session, and opening in it starts from the setup with nothing made.
    require(resident.journal->start_session(Bytes{2}), "a new session starts");
    play.open(6, 2, setup, row);
    require(play.sequence() == 1 && play.timeline_events() == 0 && play.replayed() == 0 && play.value(Picks) == 0 &&
                play.value(Team) == 1,
            "a fresh play in the new session");
    require(resident.outbox.requests().empty() && resident.outbox.made() == 0 && !sent(resident.outbox, 0),
            "an empty outbox: the previous session's requests stay behind");
    require(play.input("pick", {.now = 5, .game = 5}) == Play::Result::Applied && play.value(Picks) == 1,
            "it plays in the new session");
}

/// A U record with a pause, a timeline event and a lasting one's end round-trips; an unknown kind is malformed.
void late_record() {
    using Entry = partial::LateRecord::Entry;
    const partial::LateRecord record{
        .made = 9'000,
        .entries = {{.kind = Entry::Kind::Pause, .at = 1'000, .until = 2'000},
                    {.kind = Entry::Kind::Event, .at = 3'000, .number = 2, .game = 2'000},
                    {.kind = Entry::Kind::End, .at = 8'000, .number = 2, .game = 7'000}}};
    std::array<std::uint8_t, 64> out{};
    const auto bytes = record.encode(out);
    require(bytes.has_value(), "a late record fits");
    require(partial::LateRecord::decode(*bytes) == record, "a late record with an end round-trips");

    Bytes bad(bytes->begin(), bytes->end());
    bad[1 + 4 + 1 + 2 * 13] = 3;
    require(!partial::LateRecord::decode(bad).has_value(), "an unknown kind is malformed");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_local_tests <package-partial-golden.hex>");
    outbox();
    local_records();
    late_record();

    const auto bytes = read_hex(argv[1]);
    bricks::tet::MemoryFileStore library_files(64 * 4096);
    bricks::tet::Library library(library_files);
    const auto id = library.put(bytes);
    const auto index = bricks::tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("player");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    local_play(load);
    beacon_sequence(load);
    outbox_bounds(load);
    requests_exhausted(load);
    snapshots(load);
    power_cut_before_request(load);
    full_journal(load);
    reopen(load);
    std::cout << "partial-root outbox, local records and local play passed\n";
}
